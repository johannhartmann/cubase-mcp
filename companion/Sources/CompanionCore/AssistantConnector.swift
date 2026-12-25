// SPDX-License-Identifier: Apache-2.0
import Foundation

/** Process boundary for assistant discovery and registration, separate from UI state. */
public enum AssistantConnector {
    /** runs connect-clients off the main thread; its output lines */
    public static func run(_ mode: String, script: URL, bridge: URL?) -> [String] {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/bin/bash")
        p.arguments = [script.path, mode]
        var env = ProcessInfo.processInfo.environment
        let home = FileManager.default.homeDirectoryForCurrentUser.path
        // an app started from the Dock has a short PATH: add where the assistants' commands live
        env["PATH"] = "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:/usr/local/bin:\(home)/.local/bin"
        if let bridge { env["CUBASE_MCP_CONNECT_BRIDGE"] = bridge.path }
        p.environment = env
        let out = Pipe()
        p.standardOutput = out
        p.standardError = out
        p.standardInput = FileHandle.nullDevice
        do {
            try p.run()
            let data = out.fileHandleForReading.readDataToEndOfFile()
            p.waitUntilExit()
            return String(decoding: data, as: UTF8.self).split(separator: "\n").map(String.init).filter { !$0.isEmpty }
        } catch {
            return ["Could not run the connect script: \(error.localizedDescription)"]
        }
    }

}
