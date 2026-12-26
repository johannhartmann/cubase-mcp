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

/** Worker-only file validation; playback streams bounded segments. */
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
