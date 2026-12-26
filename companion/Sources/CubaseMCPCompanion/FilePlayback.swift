// SPDX-License-Identifier: Apache-2.0
import AVFoundation
import CompanionCore
import Foundation

/** Bounded file-segment lookahead. AVFoundation streams the file; no full-take PCM copy.
    All queue operations are serialized on MainActor, callbacks only enqueue a continuation. */
@MainActor
final class FilePlayback {
    let node: AVAudioPlayerNode
    let file: AVAudioFile
    private var generation = 0
    private var next: AVAudioFramePosition = 0
    private var first: AVAudioFramePosition = 0
    private var end: AVAudioFramePosition = 0
    init(node: AVAudioPlayerNode, file: AVAudioFile) { self.node = node; self.file = file }
    func stop() { generation += 1; node.stop() }
    func play(from: Double, loopStart: Double, loopEnd: Double, at time: AVAudioTime) {
        stop()
        let sr = file.processingFormat.sampleRate
        first = max(0, min(file.length, AVAudioFramePosition((loopStart * sr).rounded())))
        end = max(first, min(file.length, AVAudioFramePosition((loopEnd * sr).rounded())))
        guard end > first else { return }
        next = max(first, min(end - 1, AVAudioFramePosition((from * sr).rounded())))
        for _ in 0..<3 { enqueue(generation) }
        node.play(at: time)
    }
    private func enqueue(_ token: Int) {
        guard generation == token, end > first else { return }
        if next >= end { next = first }
        let count = AVAudioFrameCount(min(end - next, AVAudioFramePosition(file.processingFormat.sampleRate)))
        let start = next
        next += AVAudioFramePosition(count)
        node.scheduleSegment(file, startingFrame: start, frameCount: count, at: nil,
                             completionCallbackType: .dataConsumed) { [weak self] _ in
            Task { @MainActor in self?.enqueue(token) }
        }
    }
}

/** Worker-only preparation. Buffers are at most 64K frames regardless of file duration. */
enum AudioFilePreparation {
    static let chunk: AVAudioFrameCount = 65536
    static func peaks(_ file: AVAudioFile, columns: Int = 400) throws -> [Float] {
        guard file.length > 0, let buffer = AVAudioPCMBuffer(pcmFormat: file.processingFormat, frameCapacity: chunk) else { return [] }
        var out = [Float](repeating: 0, count: columns)
        file.framePosition = 0
        while file.framePosition < file.length {
            try Task.checkCancellation()
            let start = file.framePosition
            try file.read(into: buffer, frameCount: chunk)
            guard buffer.frameLength > 0, let channels = buffer.floatChannelData else { break }
            for i in 0..<Int(buffer.frameLength) {
                let column = min(columns - 1, Int((start + Int64(i)) * Int64(columns) / file.length))
                for c in 0..<Int(buffer.format.channelCount) { out[column] = max(out[column], abs(channels[c][i])) }
            }
        }
        file.framePosition = 0
        return out
    }
    static func difference(_ a: AVAudioFile, _ b: AVAudioFile, url: URL) throws -> AVAudioFile {
        guard let x = AVAudioPCMBuffer(pcmFormat: a.processingFormat, frameCapacity: chunk),
              let y = AVAudioPCMBuffer(pcmFormat: b.processingFormat, frameCapacity: chunk) else {
            throw CocoaError(.fileReadTooLarge)
        }
        a.framePosition = 0; b.framePosition = 0
        do {
            let output = try AVAudioFile(forWriting: url, settings: a.processingFormat.settings)
            var left = min(a.length, b.length)
            while left > 0 {
                try Task.checkCancellation()
                let count = AVAudioFrameCount(min(left, Int64(chunk)))
                try a.read(into: x, frameCount: count); try b.read(into: y, frameCount: count)
                guard x.frameLength == count, y.frameLength == count,
                      let ac = x.floatChannelData, let bc = y.floatChannelData else { throw CocoaError(.fileReadCorruptFile) }
                for c in 0..<Int(x.format.channelCount) {
                    for i in 0..<Int(count) { bc[c][i] -= ac[c][i] }
                }
                try output.write(from: y); left -= Int64(count)
            }
        }
        a.framePosition = 0; b.framePosition = 0
        return try AVAudioFile(forReading: url)
    }
}

final class ComparisonFiles {
    let a: AVAudioFile, b: AVAudioFile
    let peaksA: [Float], peaksB: [Float]
    let difference: AVAudioFile?
    let temporary: URL?
    init(a: String, b: String, differenceAllowed: Bool) throws {
        self.a = try AVAudioFile(forReading: URL(fileURLWithPath: a))
        self.b = try AVAudioFile(forReading: URL(fileURLWithPath: b))
        peaksA = try AudioFilePreparation.peaks(self.a)
        peaksB = try AudioFilePreparation.peaks(self.b)
        if differenceAllowed && self.a.processingFormat == self.b.processingFormat {
            let url = FileManager.default.temporaryDirectory.appendingPathComponent("cubase-mcp-difference-\(UUID().uuidString).caf")
            do { difference = try AudioFilePreparation.difference(self.a, self.b, url: url) }
            catch { try? FileManager.default.removeItem(at: url); throw error }
            temporary = url
        } else { difference = nil; temporary = nil }
    }
    deinit {
        if let url = temporary { DispatchQueue.global(qos: .utility).async { try? FileManager.default.removeItem(at: url) } }
    }
}

struct TakeFiles {
    var files: [AVAudioFile?] = []
    var lengths: [Double] = []
    var problems: [String] = []
    var unplayable: Set<Int> = []
    init(_ audition: Audition, revisions: [String: String]) throws {
        for take in audition.takes {
            try Task.checkCancellation()
            let now = revisions[take.file] ?? renderRevision(take.file)
            var file: AVAudioFile?
            if now.isEmpty || !FileManager.default.fileExists(atPath: take.file) {
                problems.append("Take \(take.letter): the render is missing. Render it again.")
            } else if now != take.revision {
                problems.append("Take \(take.letter) was re-rendered since the audition was prepared, so it is not played.")
            } else if let f = try? AVAudioFile(forReading: URL(fileURLWithPath: take.file)), f.length > 0 {
                file = f; lengths.append(Double(f.length) / f.processingFormat.sampleRate)
                if take.silent { problems.append("Take \(take.letter) is silent: it is not level matched.") }
            } else { problems.append("Take \(take.letter): the render cannot be read.") }
            if file == nil { unplayable.insert(take.number) }
            files.append(file)
        }
    }
}
