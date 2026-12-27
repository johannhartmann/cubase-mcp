// SPDX-License-Identifier: Apache-2.0
import Foundation
import CompanionCore

func runProcessTests() {
    let start = ProcessInfo.processInfo.systemUptime
    let silent = try? ProcessRunner.run(executable: URL(fileURLWithPath: "/bin/sh"),
        arguments: ["-c", "exec /bin/sleep 10"], timeout: 0.1)
    check(silent?.timedOut == true && ProcessInfo.processInfo.systemUptime - start < 2,
          "process: a silent open pipe cannot defeat the deadline")
    let blockedStart = ProcessInfo.processInfo.systemUptime
    let blocked = try? ProcessRunner.run(executable: URL(fileURLWithPath: "/bin/sleep"), arguments: ["10"],
        input: Data(repeating: 65, count: 1024 * 1024), timeout: 0.1)
    check(blocked?.timedOut == true && ProcessInfo.processInfo.systemUptime - blockedStart < 2,
          "process: a child that never reads stdin cannot defeat the deadline")
    let failure = try? ProcessRunner.run(executable: URL(fileURLWithPath: "/bin/sh"),
        arguments: ["-c", "printf problem >&2; exit 7"], timeout: 2)
    check(failure?.status == 7 && failure?.timedOut == false &&
          failure.map { String(decoding: $0.output, as: UTF8.self) } == "problem",
          "process: stderr and nonzero status are preserved")
    let reply = try? ProcessRunner.run(executable: URL(fileURLWithPath: "/bin/sh"),
        arguments: ["-c", "printf reply; exec /bin/sleep 10"], timeout: 2,
        complete: { String(decoding: $0, as: UTF8.self) == "reply" })
    check(reply?.status == 0 && reply?.timedOut == false, "process: a completed exchange need not wait for EOF")
    check(!ConnectionCheck.allPassed([]) &&
          !ConnectionCheck.allPassed([ConnectionCheck("HTTP", passed: false, detail: "999 tools")]) &&
          ConnectionCheck.allPassed([ConnectionCheck("HTTP", passed: true, detail: "Verbindung steht")]),
          "connection results are independent of wording and locale")
}
