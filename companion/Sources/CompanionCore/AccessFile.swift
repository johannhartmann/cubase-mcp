// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// ~/Library/Application Support/cubase-mcp/access.json, the file the extension reads before every call (see the
// README, Security). The companion is the user's own editor for it; keys it does not know are kept.
import Foundation
import Security
import Darwin

public enum AccessMode: String, CaseIterable, Identifiable {
    case paused, observe, assist, full
    public var id: String { rawValue }

    public var label: String {
        switch self {
        case .paused: return "Paused"
        case .observe: return "Observe"
        case .assist: return "Assist"
        case .full: return "Full control"
        }
    }

    public var explanation: String {
        switch self {
        case .paused: return "Nothing, not even reading."
        case .observe: return "Read the project, render and analyze. No changes."
        case .assist: return "Edit the project with undo support. Cubase commands, recording, discarding plug-in settings and saving over your project file only if you allow them."
        case .full: return "Everything."
        }
    }
}

public enum Consent: String, CaseIterable, Identifiable {
    case runCommand = "run_command", record, discard, save
    public var id: String { rawValue }
    public var label: String {
        switch self {
        case .runCommand: return "Run Cubase commands (save, record and discard require separate permission)"
        case .record: return "Start recording"
        case .discard: return "Throw plug-in settings away (replace or remove a plug-in)"
        case .save: return "Save over your project file"
        }
    }
}

public struct AccessFile {
    public var raw: JSON

    /** the name the companion calls the extension with; it keeps itself in assist so Revert works under observe */
    public static let companionClient = "cubase mcp companion"

    public init(raw: JSON = [:]) { self.raw = raw }

    public static var defaultURL: URL {
        FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/cubase-mcp/access.json")
    }

    /** a missing file is the extension's default (full); a broken one is reported, never overwritten silently */
    public static func load(from url: URL = defaultURL) throws -> AccessFile? {
        guard FileManager.default.fileExists(atPath: url.path) else { return nil }
        let data = try Data(contentsOf: url)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? JSON else {
            throw MCPError.protocolError("access.json is not a JSON object")
        }
        return AccessFile(raw: obj)
    }

    /// Serialize edits with the native editor. Reload after locking to preserve unrelated changes.
    public static func update(at url: URL = defaultURL, _ edit: (inout AccessFile) -> Void) throws -> AccessFile {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let fd = open(url.path + ".lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0o600)
        guard fd >= 0 else { throw MCPError.protocolError("Cannot access settings lock") }
        defer { close(fd) }
        guard flock(fd, LOCK_EX | LOCK_NB) == 0 else { throw MCPError.protocolError("Settings busy. Try again.") }
        var file = try load(from: url) ?? AccessFile()
        edit(&file)
        try file.save(to: url)
        return file
    }

    public func save(to url: URL = defaultURL) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let data = try JSONSerialization.data(withJSONObject: raw, options: [.prettyPrinted, .sortedKeys])
        try data.write(to: url, options: .atomic) // the extension never sees half a file
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: url.path) // it holds keys
    }

    public var paused: Bool {
        get { raw["paused"] as? Bool ?? false }
        set { raw["paused"] = newValue }
    }

    public var defaultMode: AccessMode {
        get { AccessMode(rawValue: raw["default"] as? String ?? "full") ?? .observe }
        set { raw["default"] = newValue.rawValue }
    }

    public var clients: [(name: String, mode: AccessMode)] {
        let c = raw["clients"] as? [String: Any] ?? [:]
        return c.compactMap { k, v in (v as? String).map { (k, AccessMode(rawValue: $0) ?? .observe) } }
            .sorted { $0.name < $1.name }
    }

    public mutating func setClient(_ name: String, _ mode: AccessMode?) {
        var c = raw["clients"] as? [String: Any] ?? [:]
        let key = name.lowercased().trimmingCharacters(in: .whitespaces)
        guard !key.isEmpty else { return }
        c[key] = mode?.rawValue
        raw["clients"] = c
        if mode == nil { setKey(key, nil) }
    }

    /** keys prove a client's name: a mode above the default counts only with the key (header X-Cubase-MCP-Key, or
     *  CUBASE_MCP_KEY for the stdio bridge), or any client could call itself by a trusted name */
    public func key(for name: String) -> String? {
        (raw["keys"] as? [String: Any])?[name.lowercased().trimmingCharacters(in: .whitespaces)] as? String
    }

    mutating func setKey(_ name: String, _ value: String?) {
        var k = raw["keys"] as? [String: Any] ?? [:]
        k[name.lowercased().trimmingCharacters(in: .whitespaces)] = value
        raw["keys"] = k
    }

    /** the client's key, made now if it has none (32 random bytes, hex) */
    @discardableResult
    public mutating func ensureKey(for name: String) -> String {
        if let k = key(for: name), k.count >= 16 { return k }
        var bytes = [UInt8](repeating: 0, count: 32)
        _ = SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes)
        let k = bytes.map { String(format: "%02x", $0) }.joined()
        setKey(name, k)
        return k
    }

    /** a mode above the default: the client needs its key for it */
    public func needsKey(_ name: String) -> Bool {
        guard let m = clients.first(where: { $0.name == name.lowercased() })?.mode else { return false }
        return Self.rank(m) > Self.rank(defaultMode)
    }

    static func rank(_ m: AccessMode) -> Int { [.paused, .observe, .assist, .full].firstIndex(of: m) ?? 0 }

    public var allowed: Set<Consent> {
        get { Set((raw["allow"] as? [String] ?? []).compactMap(Consent.init(rawValue:))) }
        set {
            let unknown = (raw["allow"] as? [String] ?? []).filter { Consent(rawValue: $0) == nil }
            raw["allow"] = (newValue.map(\.rawValue) + unknown).sorted()
        }
    }

    /** the mode a client gets, as the extension decides it: paused wins, then the longest name prefix; a mode above
     *  the default only with that name's key, else the default */
    public func mode(for client: String, key: String? = nil) -> AccessMode {
        if paused { return .paused }
        let l = client.lowercased()
        guard let match = clients.filter({ l.hasPrefix($0.name) }).max(by: { $0.name.count < $1.name.count }) else { return defaultMode }
        if Self.rank(match.mode) <= Self.rank(defaultMode) { return match.mode }
        if let key, let k = self.key(for: match.name), k.count >= 16, k == key { return match.mode }
        return defaultMode
    }

    /** before the first change through the companion: Revert and comparisons keep working under observe */
    public mutating func ensureCompanion() {
        if (raw["clients"] as? [String: Any])?[Self.companionClient] == nil {
            setClient(Self.companionClient, .assist)
        }
        ensureKey(for: Self.companionClient) // assist above an observe default counts only with it
    }
}
