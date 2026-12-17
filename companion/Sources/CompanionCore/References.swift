// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Reference recordings the musician approves for one project (issue #77): references.json in the extension's support
// folder, written only here. The extension reads it on every preview_audio call with 'reference' and sends at most a
// bounded excerpt of an entry's file, only while that project is open and the file is the one approved. Removing an
// entry revokes it. The assistant sees the opaque id and the label, never the path.
import Foundation

public struct ReferenceEntry: Equatable {
    public var id: String
    public var label: String
    public var path: String
    public var revision: String
    public var projectId: String
    public var projectName: String
    public var created: String

    var json: JSON {
        ["id": id, "label": label, "path": path, "revision": revision, "created": created,
         "project": ["id": projectId, "name": projectName]]
    }

    init?(json j: JSON) {
        guard let id = j["id"] as? String, let path = j["path"] as? String, let p = j["project"] as? JSON,
              let pid = p["id"] as? String else { return nil }
        self.id = id
        self.label = j["label"] as? String ?? (path as NSString).lastPathComponent
        self.path = path
        self.revision = j["revision"] as? String ?? ""
        self.projectId = pid
        self.projectName = p["name"] as? String ?? ""
        self.created = j["created"] as? String ?? ""
    }

    public init(id: String, label: String, path: String, revision: String, projectId: String, projectName: String, created: String) {
        self.id = id
        self.label = label
        self.path = path
        self.revision = revision
        self.projectId = projectId
        self.projectName = projectName
        self.created = created
    }

    /** the file is still the one approved (same name, size, modification time and content) */
    public var current: Bool { renderRevision(path) == revision }
}

public struct ReferenceFiles {
    public let root: URL
    public static let formats = ["wav", "wave", "aif", "aiff"] // what the extension reads

    public init(root: URL = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Application Support/cubase-mcp")) {
        self.root = root
    }

    public var file: URL { root.appendingPathComponent("references.json") }

    public func load() -> [ReferenceEntry] {
        guard let d = try? Data(contentsOf: file), let j = try? JSONSerialization.jsonObject(with: d) as? JSON,
              let list = j["references"] as? [JSON] else { return [] }
        return list.compactMap(ReferenceEntry.init(json:))
    }

    func save(_ list: [ReferenceEntry]) throws {
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let data = try JSONSerialization.data(withJSONObject: ["version": 1, "references": list.map(\.json)], options: [.prettyPrinted, .sortedKeys])
        try data.write(to: file, options: .atomic)
    }

    /** approves a recording for the open project: a new opaque id (the same file approved again gets a new one, the
     *  old one stays until revoked) */
    @discardableResult
    public func add(path: String, projectId: String, projectName: String, label: String? = nil) throws -> ReferenceEntry {
        guard !projectId.isEmpty else { throw MCPError.tool("open a project in Cubase first: a reference is approved for one project") }
        guard ReferenceFiles.formats.contains((path as NSString).pathExtension.lowercased()) else {
            throw MCPError.tool("a reference is a WAV or AIFF file (the extension reads those)")
        }
        let rev = renderRevision(path)
        guard !rev.isEmpty else { throw MCPError.tool("\((path as NSString).lastPathComponent) cannot be read") }
        var bytes = [UInt8](repeating: 0, count: 8)
        arc4random_buf(&bytes, bytes.count) // a CSPRNG on macOS: the id cannot be guessed
        let id = "ref_" + bytes.map { String(format: "%02x", $0) }.joined()
        let e = ReferenceEntry(id: id, label: label ?? (path as NSString).deletingPathExtension.components(separatedBy: "/").last ?? "reference",
                               path: path, revision: rev, projectId: projectId, projectName: projectName,
                               created: ISO8601DateFormatter().string(from: Date()))
        var list = load()
        list.append(e)
        try save(list)
        return e
    }

    /** revokes: the entry is gone, the extension refuses its id from the next call on */
    public func revoke(_ id: String) throws {
        try save(load().filter { $0.id != id })
    }
}

