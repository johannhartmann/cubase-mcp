// SPDX-License-Identifier: Apache-2.0
import Foundation

/** Process boundary for assistant discovery and registration, separate from UI state. */
public enum AssistantConnector {
    /** runs connect-clients off the main thread; its output lines */
    public static func run(_ mode: String, script: URL, bridge: URL?, assistant: String? = nil) -> [String] {
        var env = ProcessInfo.processInfo.environment
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        // an app started from the Dock has a short PATH: add where the assistants' commands live
        env["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:/usr/local/bin:\(home)/.local/bin"
        if let bridge { env["CUBASE_MCP_CONNECT_BRIDGE"] = bridge.path }
        do {
            let result = try ProcessRunner.run(executable: URL(fileURLWithPath: "/bin/bash"),
                arguments: [script.path, mode] + (assistant.map { [$0] } ?? []), environment: env, timeout: 180)
            var lines = String(decoding: result.output, as: UTF8.self).split(separator: "\n").map(String.init)
            if result.timedOut { lines.append("Assistant registration timed out. Check its status before retrying.") }
            else if result.status != 0 { lines.append("Connection script failed (exit \(result.status)).") }
            return lines
        } catch {
            return ["Could not run the connect script: \(error.localizedDescription)"]
        }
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
