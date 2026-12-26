// SPDX-License-Identifier: Apache-2.0
// Read-only live checks for the focused companion: connection, history and blind decisions.
// scripts/build_companion.sh && build/companion/companion-live-test [bridge]
import CompanionCore
import Foundation

var failures = 0
func check(_ ok: Bool, _ name: String) {
    if !ok { failures += 1 }
    print("\(ok ? "ok  " : "FAIL") \(name)")
}
let app = MCPClient(clientName: "Cubase MCP companion (live test)")
func main() async {
    do {
        let status = try await app.call("cubase_status")
        check((status["cubase"] as? JSON)?["running_in_cubase"] as? Bool == true, "HTTP reaches Cubase")
        let names = try await app.toolNames()
        for tool in ["cubase_status", "list_changes", "revert_changes", "audition_takes"] {
            check(names.contains(tool), "retained workflow: \(tool)")
        }
        let history = try await app.call("list_changes", ["limit": 20])
        check(history["change_sets"] is [JSON], "assistant history readable")
        _ = try AuditionFiles().load()
        check(true, "blind decisions readable")
        let bridge = CommandLine.arguments.count > 1 ? URL(fileURLWithPath: CommandLine.arguments[1]) : Installation().resolveBridge().bridge
        if let bridge {
            let result = await Task.detached { StdioProbe.run(bridge: bridge, port: app.port) }.value
            check(result.error == nil && result.tools > 0, "stdio bridge reaches Cubase")
        } else { check(false, "stdio bridge installed") }
        let after = try await app.call("cubase_status")
        check((status["project"] as? JSON)?["id"] as? String == (after["project"] as? JSON)?["id"] as? String,
              "open project identity unchanged")
    } catch { print(error); failures += 1 }
    exit(failures == 0 ? 0 : 1)
}
Task { await main() }
RunLoop.main.run()
