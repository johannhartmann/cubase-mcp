// SPDX-License-Identifier: Apache-2.0
public struct ConnectionCheck: Identifiable {
    public let id: String
    public let passed: Bool
    public let detail: String
    public init(_ id: String, passed: Bool, detail: String) {
        self.id = id; self.passed = passed; self.detail = detail
    }
    public static func allPassed(_ results: [ConnectionCheck]) -> Bool {
        !results.isEmpty && results.allSatisfy(\.passed)
    }
}
