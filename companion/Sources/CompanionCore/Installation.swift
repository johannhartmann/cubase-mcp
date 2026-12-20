// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// What is installed where, the previous version kept by install.sh for a rollback, and the latest release
// (issue #15). Paths are relative to a home folder so tests can use a throwaway one.
import Foundation

public struct Installation {
    public let home: URL
    /** "/" on a Mac; a throwaway folder in tests (where the .pkg installs for all users) */
    public let systemRoot: URL

    public init(home: URL = FileManager.default.homeDirectoryForCurrentUser, systemRoot: URL = URL(fileURLWithPath: "/")) {
        self.home = home
        self.systemRoot = systemRoot
    }

    public var userExtension: URL { home.appendingPathComponent("Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3") }
    public var userBridge: URL { home.appendingPathComponent("Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio") }
    /** install.sh puts the optional companion here */
    public var userApp: URL { home.appendingPathComponent("Applications/Cubase MCP.app") }
    public var previousFolder: URL { home.appendingPathComponent("Library/Application Support/cubase-mcp/previous") }
    public var previousExtension: URL { previousFolder.appendingPathComponent("CubaseMCP.vst3") }
    public var previousBridge: URL { previousFolder.appendingPathComponent("cubase-mcp-stdio") }
    public var previousApp: URL { previousFolder.appendingPathComponent("Cubase MCP.app") }
    /** the signed .pkg installs here (for all users) */
    public static let systemExtension = URL(fileURLWithPath: "/Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3")
    public var systemExtensionURL: URL { systemRoot.appendingPathComponent("Library/Audio/Plug-Ins/VST3/CubaseMCP.vst3") }
    public var systemBridge: URL { systemRoot.appendingPathComponent("Library/Application Support/cubase-mcp/bin/cubase-mcp-stdio") }

    public static func bundleVersion(_ bundle: URL) -> String? {
        let plist = bundle.appendingPathComponent("Contents/Info.plist")
        guard let d = NSDictionary(contentsOf: plist) else { return nil }
        return d["CFBundleShortVersionString"] as? String
    }

    public var extensionVersion: String? { Self.bundleVersion(userExtension) ?? Self.bundleVersion(systemExtensionURL) }
    public var previousVersion: String? { Self.bundleVersion(previousExtension) }

    /** both a per-user and a system copy: Cubase would find the same plug-in class twice */
    public func duplicate(systemPath: URL? = nil) -> Bool {
        let fm = FileManager.default
        return fm.fileExists(atPath: userExtension.path) && fm.fileExists(atPath: (systemPath ?? systemExtensionURL).path)
    }

    // --- which stdio bridge clients should start (#36) ---------------------------------------------------------

    public struct BridgeChoice: Equatable {
        public enum Source: String { case user = "for you (install.sh)", system = "for all users (.pkg)" }
        public var bridge: URL?   // nil: none usable; the stdio entries cannot be offered
        public var source: Source?
        public var explanation: String
        public var warning: Bool  // ambiguous or nothing usable: the user should act
    }

    /** one answer for the probe, the shown command and the generated client settings: the bridge of the installation
     *  whose extension is installed; the other one only when that has no usable bridge (said so) */
    public func resolveBridge() -> BridgeChoice {
        let fm = FileManager.default
        func usable(_ u: URL) -> Bool { fm.isExecutableFile(atPath: u.path) && !isDirectory(u) }
        func isDirectory(_ u: URL) -> Bool { var d: ObjCBool = false; return fm.fileExists(atPath: u.path, isDirectory: &d) && d.boolValue }
        let uExt = fm.fileExists(atPath: userExtension.path), sExt = fm.fileExists(atPath: systemExtensionURL.path)
        let uOK = usable(userBridge), sOK = usable(systemBridge)
        var notes: [String] = []
        for (u, ok) in [(userBridge, uOK), (systemBridge, sOK)] where !ok && fm.fileExists(atPath: u.path) {
            notes.append("\(u.path) exists but cannot be run (not an executable file): install again, or chmod 755 it.")
        }
        let preferred: BridgeChoice.Source? = uExt && !sExt ? .user : (sExt && !uExt ? .system : (uExt && sExt ? .user : nil))
        func pick(_ s: BridgeChoice.Source) -> URL { s == .user ? userBridge : systemBridge }
        func ok(_ s: BridgeChoice.Source) -> Bool { s == .user ? uOK : sOK }
        let other: (BridgeChoice.Source) -> BridgeChoice.Source = { $0 == .user ? .system : .user }
        var chosen: BridgeChoice.Source?
        var warning = !notes.isEmpty
        if uExt && sExt {
            notes.insert("The extension is installed twice (for you and for all users). Remove one of them; until then the bridge installed for you is used.", at: 0)
            warning = true
        }
        if let p = preferred {
            if ok(p) { chosen = p }
            else if ok(other(p)) {
                chosen = other(p)
                notes.append("The extension is installed \(p.rawValue), but its bridge is missing; the bridge installed \(other(p).rawValue) is used. Install again to get a matching pair.")
                warning = true
            }
        } else if uOK != sOK {
            chosen = uOK ? .user : .system
            notes.append("No extension is installed; only the bridge \(chosen!.rawValue) was found.")
            warning = true
        } else if uOK && sOK {
            chosen = .user
            notes.append("No extension is installed, but two bridges are: the one installed for you is used.")
            warning = true
        }
        guard let c = chosen else {
            notes.append("No usable stdio bridge was found (looked in \(userBridge.path) and \(systemBridge.path)). Install with install.sh or the .pkg; HTTP clients and the Claude Desktop bundle do not need it.")
            return BridgeChoice(bridge: nil, source: nil, explanation: notes.joined(separator: " "), warning: true)
        }
        notes.insert("Using the bridge installed \(c.rawValue): \(pick(c).path).", at: 0)
        return BridgeChoice(bridge: pick(c), source: c, explanation: notes.joined(separator: " "), warning: warning)
    }

    // --- rollback (#15, #37) -----------------------------------------------------------------------------------

    /** the oldest extension this companion works with (it uses cubase_status, list_changes, export_mix, analyze_audio,
     *  revert_changes, begin/end_changes, all present since 0.9.0). A rollback that keeps this companion refuses
     *  anything older. */
    public static let companionNeedsExtension = "0.9.0"

    public enum RollbackError: Error, CustomStringConvertible, Equatable {
        case cubaseRunning, nothingToRollBack, invalid(String)
        case restored(String)               // a move failed; every earlier move was undone
        case inconsistent(String, String)   // a move failed and undoing it failed too: the exact state, the way out
        public var description: String {
            switch self {
            case .cubaseRunning: return "Quit Cubase first: the extension can only be replaced while Cubase is closed."
            case .nothingToRollBack: return "No previous version is kept (install.sh keeps the one it replaces)."
            case let .invalid(why): return "Rollback refused: \(why). Nothing was changed."
            case let .restored(why): return "Rollback failed: \(why). Everything was put back: the installed version is unchanged."
            case let .inconsistent(why, state):
                return "Rollback failed: \(why), and the files could not all be put back. Now: \(state) To recover, keep Cubase closed and run install.sh again (it installs a complete version), or move the files back by hand."
            }
        }
    }

    public struct RollbackResult: Equatable {
        public var from: String?
        public var to: String?
        public var companionFrom: String?
        public var companionTo: String? // nil: the companion was not swapped
        public var message: String {
            var m = "Rolled back from \(from ?? "?") to \(to ?? "?"). Start Cubase to load it; Rollback again goes forward."
            if let t = companionTo { m += " The companion is now \(t) on disk: quit it and open it again." }
            else { m += " The companion stays at \(companionFrom ?? "this version"); it works with extension \(Installation.companionNeedsExtension) and later." }
            return m
        }
    }

    public typealias Mover = (URL, URL) throws -> Void

    /** what is where right now, for a message after a failed rollback */
    public func describeState(swap: URL? = nil) -> String {
        let fm = FileManager.default
        func v(_ u: URL, _ bundle: Bool) -> String {
            guard fm.fileExists(atPath: u.path) else { return "missing" }
            return bundle ? (Self.bundleVersion(u) ?? "present") : "present"
        }
        var parts = ["extension \(v(userExtension, true)) at \(userExtension.path)", "bridge \(v(userBridge, false)) at \(userBridge.path)",
                     "kept extension \(v(previousExtension, true)), kept bridge \(v(previousBridge, false))"]
        if fm.fileExists(atPath: userApp.path) || fm.fileExists(atPath: previousApp.path) {
            parts.append("companion \(v(userApp, true)), kept companion \(v(previousApp, true))")
        }
        if let swap, let left = try? fm.contentsOfDirectory(atPath: swap.path), !left.isEmpty {
            parts.append("in \(swap.path): \(left.sorted().joined(separator: ", "))")
        }
        return parts.joined(separator: "; ") + "."
    }

    /** swaps the installed and the kept previous version (extension, bridge and, if one is kept, the companion with its
     *  MCP bundle); running it again goes forward. All moves are journaled: if one fails, the earlier ones are undone;
     *  if that fails too, the error says exactly what is where. */
    public func rollback(cubaseRunning: Bool, move: Mover = { try FileManager.default.moveItem(at: $0, to: $1) }) throws -> RollbackResult {
        if cubaseRunning { throw RollbackError.cubaseRunning }
        let fm = FileManager.default
        guard fm.fileExists(atPath: previousExtension.path) else { throw RollbackError.nothingToRollBack }
        // validate what would be installed before touching anything
        guard let to = Self.bundleVersion(previousExtension) else { throw RollbackError.invalid("the kept extension has no readable version") }
        if fm.fileExists(atPath: previousBridge.path) && !fm.isExecutableFile(atPath: previousBridge.path) {
            throw RollbackError.invalid("the kept bridge is not executable")
        }
        if fm.fileExists(atPath: userBridge.path) && !fm.fileExists(atPath: previousBridge.path) {
            // the current bridge would move away and none would take its place (#37)
            throw RollbackError.invalid("the kept version has no stdio bridge, so rolling back would leave none; install that version again instead")
        }
        let swapApp = fm.fileExists(atPath: previousApp.path)
        if swapApp && Self.bundleVersion(previousApp) == nil { throw RollbackError.invalid("the kept companion has no readable version") }
        let bundle = "Contents/Resources/cubase-mcp.mcpb"
        if swapApp && fm.fileExists(atPath: userApp.appendingPathComponent(bundle).path)
            && ((try? fm.attributesOfItem(atPath: previousApp.appendingPathComponent(bundle).path)[.size] as? Int) ?? 0) == 0 {
            throw RollbackError.invalid("the kept companion has no MCP bundle (cubase-mcp.mcpb)")
        }
        if !swapApp && isNewer(Self.companionNeedsExtension, than: to) {
            throw RollbackError.invalid("this companion needs extension \(Self.companionNeedsExtension) or later, the kept one is \(to)")
        }
        let from = Self.bundleVersion(userExtension)
        let companionFrom = Self.bundleVersion(userApp)
        let swap = previousFolder.appendingPathComponent(".swap-\(getpid())")
        if fm.fileExists(atPath: swap.path) { throw RollbackError.invalid("\(swap.path) is left from an earlier rollback; move its contents back first") }
        do {
            try fm.createDirectory(at: swap, withIntermediateDirectories: true)
            try fm.createDirectory(at: userExtension.deletingLastPathComponent(), withIntermediateDirectories: true)
            try fm.createDirectory(at: userBridge.deletingLastPathComponent(), withIntermediateDirectories: true)
            if swapApp { try fm.createDirectory(at: userApp.deletingLastPathComponent(), withIntermediateDirectories: true) }
        } catch {
            try? fm.removeItem(at: swap)
            throw RollbackError.invalid("could not prepare the swap (\(error.localizedDescription))")
        }
        var pairs = [(userExtension, previousExtension), (userBridge, previousBridge)]
        if swapApp { pairs.append((userApp, previousApp)) }
        // the plan: current -> swap, kept -> current, swap -> kept
        var plan: [(URL, URL)] = []
        let had = pairs.map { fm.fileExists(atPath: $0.0.path) }
        for (i, (cur, _)) in pairs.enumerated() where had[i] { plan.append((cur, swap.appendingPathComponent(cur.lastPathComponent))) }
        for (cur, prev) in pairs where fm.fileExists(atPath: prev.path) { plan.append((prev, cur)) }
        for (i, (cur, prev)) in pairs.enumerated() where had[i] { plan.append((swap.appendingPathComponent(cur.lastPathComponent), prev)) }
        var done: [(URL, URL)] = []
        for (src, dst) in plan {
            do {
                try move(src, dst)
                done.append((src, dst))
            } catch {
                let why = "moving \(src.lastPathComponent) to \(dst.deletingLastPathComponent().path) failed (\(error.localizedDescription))"
                var undoFailed = false
                for (s, d) in done.reversed() {
                    do { try move(d, s) } catch { undoFailed = true; break }
                }
                if undoFailed { throw RollbackError.inconsistent(why, describeState(swap: swap)) }
                try? fm.removeItem(at: swap)
                throw RollbackError.restored(why)
            }
        }
        try? fm.removeItem(at: swap)
        return RollbackResult(from: from, to: to, companionFrom: companionFrom, companionTo: swapApp ? Self.bundleVersion(userApp) : nil)
    }
}

public struct Release {
    public var version: String
    public var notes: String
    public var url: URL
    public var assets: [String]

    /** from GitHub's /releases/latest answer */
    public init?(github j: JSON) {
        guard let tag = j["tag_name"] as? String, let u = (j["html_url"] as? String).flatMap(URL.init(string:)) else { return nil }
        version = tag.hasPrefix("v") ? String(tag.dropFirst()) : tag
        notes = j["body"] as? String ?? ""
        url = u
        assets = ((j["assets"] as? [JSON]) ?? []).compactMap { $0["name"] as? String }
    }

    public static let latestURL = URL(string: "https://api.github.com/repos/johannhartmann/cubase-mcp/releases/latest")!
}

/** numeric comparison of "1.2.10" style versions; true if a is newer than b */
public func isNewer(_ a: String, than b: String) -> Bool {
    let pa = a.split(separator: ".").map { Int($0) ?? 0 }, pb = b.split(separator: ".").map { Int($0) ?? 0 }
    for i in 0 ..< max(pa.count, pb.count) {
        let x = i < pa.count ? pa[i] : 0, y = i < pb.count ? pb[i] : 0
        if x != y { return x > y }
    }
    return false
}
