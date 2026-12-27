// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Commands and manual snippets from the detected paths and port. Automatic
// registration uses AssistantConnector and the installer's connect-clients script.
import Foundation

public enum ClientSetup {
    public static let serverName = "cubase-mcp"

    /** the bridge Installation.resolveBridge() chooses (the per-user path if none is usable, for messages) */
    public static var bridgeURL: URL {
        let i = Installation()
        return i.resolveBridge().bridge ?? i.userBridge
    }

    public static func httpURL(port: Int) -> String { "http://127.0.0.1:\(port)/mcp" }

    /** 'key': the client's key from access.json, for a mode above the default */
    public static func claudeCodeCommand(port: Int, key: String? = nil) -> String {
        "claude mcp add --scope user --transport http \(serverName) \(httpURL(port: port))" +
            (key.map { " --header \"X-Cubase-MCP-Key: \($0)\"" } ?? "")
    }

    /** assistants that take the plugin (the connection and the Agent Skills in one step) */
    public enum PluginClient: String, CaseIterable, Identifiable {
        case claudeCode = "Claude Code", codex = "Codex and ChatGPT", antigravity = "Antigravity", geminiCLI = "Gemini CLI", geminiMac = "Gemini for Mac"
        public var id: String { rawValue }
    }

    /** the same commands as in docs/clients.md */
    public static func pluginCommands(_ client: PluginClient) -> String {
        let repo = "johannhartmann/cubase-mcp-plugin", url = "https://github.com/\(repo)", plugin = "\(serverName)@\(serverName)"
        switch client {
        case .claudeCode: return "claude plugin marketplace add \(repo) && claude plugin install \(plugin)"
        // Codex shows a plugin's tools only up to 64 KB: the server is its own entry, the plugin brings the skills
        case .codex: return "codex mcp add \(serverName) --url \(httpURL(port: MCPClient.defaultPort)) && codex plugin marketplace add \(repo) && codex plugin add \(plugin)"
        case .antigravity: return "agy plugin install \(url)"
        case .geminiCLI: return "gemini extensions install \(url)"
        case .geminiMac: return "/Applications/Gemini.app/Contents/Helpers/agy plugin install \(url)" // then its Antigravity button
        }
    }

    /** the connection alone, for someone who does not want the plugin, or with another port than the plugin's */
    public static func serverCommand(_ client: PluginClient, port: Int) -> String {
        switch client {
        case .claudeCode: return claudeCodeCommand(port: port)
        case .codex: return "codex mcp add \(serverName) --url \(httpURL(port: port))"
        case .antigravity: return "agy mcp add --type http \(serverName) \(httpURL(port: port))"
        case .geminiMac: return "/Applications/Gemini.app/Contents/Helpers/agy mcp add --type http \(serverName) \(httpURL(port: port))"
        case .geminiCLI: return "gemini mcp add --transport http --scope user \(serverName) \(httpURL(port: port))"
        }
    }

    public static func httpEntry(port: Int, key: String? = nil) -> JSON {
        var e: JSON = ["type": "http", "url": httpURL(port: port)]
        if let key { e["headers"] = ["X-Cubase-MCP-Key": key] }
        return e
    }

    public static func stdioEntry(bridge: String, port: Int, key: String? = nil) -> JSON {
        var e: JSON = port == MCPClient.defaultPort ? ["command": bridge] : ["command": bridge, "args": ["--port", "\(port)"]]
        if let key { e["env"] = ["CUBASE_MCP_KEY": key] }
        return e
    }

    public static func snippet(_ entry: JSON) -> String {
        let obj: JSON = ["mcpServers": [serverName: entry]]
        let data = (try? JSONSerialization.data(withJSONObject: obj, options: [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes])) ?? Data()
        return String(decoding: data, as: UTF8.self)
    }


}

/** The stdio connection test (issue #7): the bridge as a client would start it, initialize, tools/list and cubase_status. */
public enum StdioProbe {
    public struct Result {
        public var tools: Int
        public var running: Bool
        public var error: String?
    }

    public static func run(bridge: URL, port: Int, timeout: TimeInterval = 15) -> Result {
        guard FileManager.default.isExecutableFile(atPath: bridge.path) else {
            return Result(tools: 0, running: false, error: "the bridge is not installed at \(bridge.path)")
        }
        let messages: [JSON] = [
            ["jsonrpc": "2.0", "id": 1, "method": "initialize",
             "params": ["protocolVersion": "2025-06-18", "capabilities": [:] as JSON, "clientInfo": ["name": "Cubase MCP companion (stdio test)", "version": "1"]]],
            ["jsonrpc": "2.0", "method": "notifications/initialized"],
            ["jsonrpc": "2.0", "id": 2, "method": "tools/list"],
            ["jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": ["name": "cubase_status", "arguments": [:] as JSON]],
        ]
        func answers(_ data: Data) -> [Int: JSON] {
            var found: [Int: JSON] = [:]
            for line in data.split(separator: 0x0A) {
                if let obj = try? JSONSerialization.jsonObject(with: Data(line)) as? JSON,
                   let id = obj["id"] as? Int { found[id] = obj }
            }
            return found
        }
        var input = Data()
        for message in messages {
            guard let line = try? JSONSerialization.data(withJSONObject: message) else { continue }
            input.append(line); input.append(0x0A)
        }
        let reply: ProcessRunner.Result
        do {
            reply = try ProcessRunner.run(executable: bridge, arguments: ["--port", "\(port)"],
                input: input, timeout: timeout, complete: { data in
                    let found = answers(data)
                    return [1, 2, 3].allSatisfy { found[$0] != nil }
                })
        } catch { return Result(tools: 0, running: false, error: "could not check the bridge: \(error)") }
        if reply.timedOut { return Result(tools: 0, running: false, error: "the bridge connection check timed out") }
        let responses = answers(reply.output)
        let tools = ((responses[2]?["result"] as? JSON)?["tools"] as? [JSON])?.count ?? 0
        let status = (responses[3]?["result"] as? JSON)
        let running = ((status?["structuredContent"] as? JSON)?["cubase"] as? JSON)?["running_in_cubase"] as? Bool ?? false
        if !(responses[1]?["result"] is JSON) { return Result(tools: 0, running: false, error: "the bridge did not initialize successfully") }
        if tools == 0 { return Result(tools: 0, running: false, error: "the bridge started, but the extension is not reachable (tools appear once Cubase runs)") }
        return Result(tools: tools, running: running, error: running ? nil : "cubase_status did not answer from Cubase")
    }
}
