// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Synchronized playback of several takes (issue #51), built like the A/B player (#13): every take plays at the same
// time in one engine from the same start; switching only changes which one is audible, so it is gapless and keeps
// the position. The loop is the shortest take or a range of it. Each take plays at the gain audition_takes matched
// (never above 0 dB); the files are never changed. A new loop range, a seek or a device change restarts all takes
// together at the carried-over position.
import AVFoundation
import CompanionCore
import Foundation

@MainActor
final class TakesPlayer: ObservableObject {
    @Published var current = 1          // the take audible (number; shown as a letter)
    @Published var playing = false
    @Published var position: Double = 0 // seconds from the takes' start
    @Published var length: Double = 0   // the shortest playable take
    @Published var loop: LoopRange?
    @Published var matching = true { didSet { applyGains() } }
    @Published var error: String?
    @Published var problems: [String] = [] // per take, by letter only (nothing that tells which take is which)
    @Published var unplayable: Set<Int> = []
    private(set) var loadedKey = ""

    private let engine = AVAudioEngine()
    private var nodes: [AVAudioPlayerNode] = []
    private var buffers: [AVAudioPCMBuffer?] = []
    private var gains: [Double] = []
    private var clock: LoopClock?
    private var startPosition: Double = 0 // where the running playback started
    private var timer: Timer?
    private var configObserver: NSObjectProtocol?

    init() {
        // a device change (headphones in or out) stops the engine: reconnect and go on where it was
        configObserver = NotificationCenter.default.addObserver(forName: .AVAudioEngineConfigurationChange, object: engine, queue: .main) { [weak self] _ in
            Task { @MainActor in self?.deviceChanged() }
        }
    }

    /** the output device changed (the engine stopped): reconnect and, if it was playing, go on where it was */
    func deviceChanged() {
        let was = playing
        stop()
        connect()
        if was { play() }
    }

    /** companion-player-test only: play without sound */
    func silenceOutput() { engine.mainMixerNode.outputVolume = 0 }

    /** loads every take of the audition; 'revisions' are the renders as they are now (a changed one is not played) */
    func load(_ au: Audition, revisions: [String: String], key: String) {
        stop()
        loadedKey = key
        for n in nodes { engine.detach(n) }
        nodes = []
        buffers = []
        gains = au.takes.map(\.gainDb)
        error = nil
        problems = []
        unplayable = []
        loop = nil
        position = 0
        var lengths: [Double] = []
        for t in au.takes {
            let n = AVAudioPlayerNode()
            engine.attach(n)
            nodes.append(n)
            var b: AVAudioPCMBuffer?
            let now = revisions[t.file] ?? renderRevision(t.file)
            if now.isEmpty || !FileManager.default.fileExists(atPath: t.file) {
                problems.append("Take \(t.letter): the render is missing. Ask your assistant to render it again and prepare a new audition.")
            } else if now != t.revision {
                problems.append("Take \(t.letter) was re-rendered since the audition was prepared, so it is not played: it is not the audio that was measured and matched. Ask for a new audition.")
            } else if let f = try? AVAudioFile(forReading: URL(fileURLWithPath: t.file)), let r = ABPlayer.read(f), r.frameLength > 0 {
                b = r
                lengths.append(Double(r.frameLength) / r.format.sampleRate)
                if t.silent { problems.append("Take \(t.letter) is silent: it plays nothing and is not level matched.") }
            } else {
                problems.append("Take \(t.letter): the render cannot be read.")
            }
            if b == nil { unplayable.insert(t.number) }
            buffers.append(b)
        }
        clock = LoopClock(lengths: lengths)
        length = clock?.length ?? 0
        if clock == nil { error = "No take can be played." }
        else if let lo = lengths.min(), let hi = lengths.max(), hi - lo > 0.05 {
            problems.append(String(format: "The takes differ in length: all loop over the shortest (%.1f s).", lo))
        }
        current = au.takes.first { !unplayable.contains($0.number) }?.number ?? 1
        connect()
        applyGains()
    }

    private func connect() {
        guard let fmt = buffers.compactMap({ $0 }).first?.format else { return }
        for (i, n) in nodes.enumerated() {
            engine.disconnectNodeOutput(n)
            engine.connect(n, to: engine.mainMixerNode, format: buffers[i]?.format ?? fmt)
        }
    }

    private func applyGains() {
        for (i, n) in nodes.enumerated() {
            n.volume = i + 1 == current ? playbackGain(db: i < gains.count ? gains[i] : 0, matching: matching) : 0
        }
    }

    /** gapless: every take keeps playing, only the audible one changes */
    func select(_ n: Int) {
        guard n >= 1, n <= nodes.count, !unplayable.contains(n) else { return }
        current = n
        applyGains()
    }

    /** all takes from the same position at the same host time: to the loop's end once, then the loop, looped */
    func play(from p: Double? = nil) {
        guard let clock else { return }
        do {
            if !engine.isRunning { try engine.start() }
        } catch {
            self.error = "No audio output: \(error.localizedDescription)"
            return
        }
        for n in nodes { n.stop() }
        let s = clock.carry(p ?? position, into: loop)
        let ls = loop?.start ?? 0, le = loop?.end ?? clock.length
        let start = AVAudioTime(hostTime: mach_absolute_time() + AVAudioTime.hostTime(forSeconds: 0.1))
        for (i, n) in nodes.enumerated() {
            guard let b = buffers[i] else { continue }
            let sr = b.format.sampleRate
            if let first = Self.slice(b, from: s * sr, to: le * sr), first.frameLength > 0 { n.scheduleBuffer(first, at: nil) }
            if let looped = Self.slice(b, from: ls * sr, to: le * sr) { n.scheduleBuffer(looped, at: nil, options: [.loops]) }
            n.play(at: start)
        }
        startPosition = s
        position = s
        playing = true
        applyGains()
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.tick() }
        }
    }

    /** stops and keeps the position: Play goes on from there */
    func stop() {
        for n in nodes { n.stop() }
        timer?.invalidate()
        timer = nil
        playing = false
    }

    func seek(_ p: Double) {
        guard let clock else { return }
        if playing { play(from: p) } else { position = clock.carry(p, into: loop) }
    }

    func setLoopStart() { setLoop(clock?.loop(position, loop?.end ?? length)) }
    func setLoopEnd() { setLoop(clock?.loop(loop?.start ?? 0, position)) }
    func clearLoop() { setLoop(nil) }

    private func setLoop(_ l: LoopRange?) {
        guard l != loop else { return }
        loop = l
        if playing { play() } else if let clock { position = clock.carry(position, into: l) }
    }

    private func tick() {
        guard let clock, let ref = nodes.indices.first(where: { buffers[$0] != nil }).map({ nodes[$0] }),
              let t = ref.lastRenderTime, let p = ref.playerTime(forNodeTime: t), p.sampleTime >= 0 else { return }
        position = clock.position(elapsed: Double(p.sampleTime) / p.sampleRate, start: startPosition, loop: loop)
    }

    /** frames [from, to) of a buffer, as a buffer of its own */
    static func slice(_ b: AVAudioPCMBuffer, from: Double, to: Double) -> AVAudioPCMBuffer? {
        let s = max(0, min(Int(b.frameLength), Int(from.rounded()))), e = max(s, min(Int(b.frameLength), Int(to.rounded())))
        guard let out = AVAudioPCMBuffer(pcmFormat: b.format, frameCapacity: AVAudioFrameCount(max(1, e - s))),
              let src = b.floatChannelData, let dst = out.floatChannelData else { return nil }
        out.frameLength = AVAudioFrameCount(e - s)
        for ch in 0 ..< Int(b.format.channelCount) {
            dst[ch].update(from: src[ch].advanced(by: s), count: e - s)
        }
        return out
    }
}
