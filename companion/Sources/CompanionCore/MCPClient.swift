// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// A small MCP client for the extension's Streamable HTTP endpoint: one POST per call, no session.
import Foundation

public typealias JSON = [String: Any]

public enum MCPError: Error, CustomStringConvertible, Equatable {
    case notReachable(String)  // nothing listens on the port (Cubase closed or the extension inactive)
    case protocolError(String) // an answer that is not what MCP promises
    case tool(String)          // the tool ran and reported an error (its text, for the user)

    public var description: String {
        switch self {
        case let .notReachable(s): return s
        case let .protocolError(s): return s
        case let .tool(s): return s
        }
    }
}

/** Shared client contract for app workflows and tests: one tool call (MCPClient, or a mock in tests). */
public protocol ToolCalling: AnyObject {
    func call(_ tool: String, _ args: JSON, timeout: TimeInterval?) async throws -> JSON
}

public extension ToolCalling {
    func call(_ tool: String, _ args: JSON = [:]) async throws -> JSON { try await call(tool, args, timeout: nil) }
}

public final class MCPClient: ToolCalling, @unchecked Sendable {
    public let port: Int
    public let clientName: String
    private let session: URLSession
    private var nextId = 1
    private let lock = NSLock()
    private var ownCalls: [String: Int] = [:]  // tools/call per tool made by this client (counted when sent)
    private var ownFailed: [String: Int] = [:] // ... of them answered with an error

    /** this client's own calls and failures per tool, to tell its calls apart from other clients' in diagnostics */
    public var ownUsage: (calls: [String: Int], failed: [String: Int]) { lock.withLock { (ownCalls, ownFailed) } }

    public static let defaultPort = 7720

    public init(port: Int = MCPClient.defaultPort, clientName: String = "Cubase MCP companion", timeout: TimeInterval = 30) {
        self.port = port
        self.clientName = clientName
        let cfg = URLSessionConfiguration.ephemeral
        cfg.timeoutIntervalForRequest = timeout
        cfg.timeoutIntervalForResource = 900 // renders of long ranges
        cfg.connectionProxyDictionary = [:]   // 127.0.0.1 never goes through a proxy
        session = URLSession(configuration: cfg)
    }

    public var url: URL { URL(string: "http://127.0.0.1:\(port)/mcp")! }

    /** a raw JSON-RPC request; returns "result" */
    public func request(_ method: String, _ params: JSON = [:], timeout: TimeInterval? = nil) async throws -> JSON {
        let id = lock.withLock { () -> Int in
            defer { nextId += 1 }
            return nextId
        }
        let body: JSON = ["jsonrpc": "2.0", "id": id, "method": method, "params": params]
        var req = URLRequest(url: url)
        req.httpMethod = "POST"
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.setValue("application/json, text/event-stream", forHTTPHeaderField: "Accept")
        req.setValue(clientName, forHTTPHeaderField: "User-Agent") // the extension names the client by it
        if let key = (try? AccessFile.load())??.key(for: AccessFile.companionClient),
           clientName.lowercased().hasPrefix(AccessFile.companionClient) {
            req.setValue(key, forHTTPHeaderField: "X-Cubase-MCP-Key") // its mode in access.json counts only with it
        }
        if let timeout { req.timeoutInterval = timeout }
        req.httpBody = try JSONSerialization.data(withJSONObject: body)
        let data: Data
        do {
            (data, _) = try await session.data(for: req)
        } catch let e as URLError where [.cannotConnectToHost, .networkConnectionLost, .cannotFindHost, .timedOut].contains(e.code) {
            throw MCPError.notReachable(e.code == .timedOut ? "Cubase did not answer in time" : "nothing answers on port \(port)")
        }
        guard let obj = try? JSONSerialization.jsonObject(with: data) as? JSON else {
            throw MCPError.protocolError("the answer is not JSON")
        }
        if let err = obj["error"] as? JSON {
            throw MCPError.protocolError(err["message"] as? String ?? "error")
        }
        guard let result = obj["result"] as? JSON else { throw MCPError.protocolError("no result") }
        return result
    }

    /** calls a tool; returns its structuredContent, or throws its error text */
    public func call(_ tool: String, _ args: JSON = [:], timeout: TimeInterval? = nil) async throws -> JSON {
        lock.withLock { ownCalls[tool, default: 0] += 1 }
        let r: JSON
        do { r = try await request("tools/call", ["name": tool, "arguments": args], timeout: timeout) } catch {
            lock.withLock { ownFailed[tool, default: 0] += 1 }
            throw error
        }
        let text = ((r["content"] as? [JSON])?.first?["text"] as? String) ?? ""
        if r["isError"] as? Bool == true {
            lock.withLock { ownFailed[tool, default: 0] += 1 }
            throw MCPError.tool(text.hasPrefix("Error: ") ? String(text.dropFirst(7)) : text)
        }
        if let s = r["structuredContent"] as? JSON { return s }
        if let d = text.data(using: .utf8), let s = try? JSONSerialization.jsonObject(with: d) as? JSON { return s }
        return ["text": text]
    }

    /** tools/list names (the connection test: read-only) */
    public func toolNames() async throws -> [String] {
        try await toolList().compactMap { $0["name"] as? String }
    }

    /** tools/list as the extension describes them (name, annotations ...) */
    public func toolList() async throws -> [JSON] {
        let r = try await request("tools/list")
        return (r["tools"] as? [JSON]) ?? []
    }
}

public extension ToolCalling {
    /// An empty plan is meaningful only when the server returned a valid preview.
    func revertPreview(_ id: String) async throws -> [JSON] {
        let reply = try await call("revert_changes", ["change_set": id, "confirm": false])
        guard reply["change_set"] as? String == id, let plan = reply["plan"] as? [JSON] else {
            throw MCPError.protocolError("Invalid revert_changes preview")
        }
        return plan
    }
}
