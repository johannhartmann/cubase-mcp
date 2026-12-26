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
    private var files: [AVAudioFile?] = []
    private var streams: [FilePlayback?] = []
    private var loadGeneration = 0
    private var loadTask: Task<TakeFiles, Error>?
    @Published var loading = false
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
        guard !loading else { return } // preparation connects to the current device when it completes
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
        files = []; streams = []; clock = nil; length = 0
        gains = au.takes.map(\.gainDb)
        error = nil; problems = []; unplayable = []; loop = nil; position = 0
        loadTask?.cancel(); loadGeneration += 1
        let token = loadGeneration
        loading = true
        let task = Task.detached(priority: .userInitiated) { try TakeFiles(au, revisions: revisions) }
        loadTask = task
        Task { [weak self] in
            do {
                let ready = try await task.value
                guard let self, self.loadGeneration == token else { return }
                self.files = ready.files; self.problems = ready.problems; self.unplayable = ready.unplayable
                self.nodes = ready.files.map { _ in AVAudioPlayerNode() }
                for node in self.nodes { self.engine.attach(node) }
                self.streams = ready.files.map { _ in nil }
                self.clock = LoopClock(lengths: ready.lengths)
                self.length = self.clock?.length ?? 0
                if self.clock == nil { self.error = "No take can be played." }
                else if let lo = ready.lengths.min(), let hi = ready.lengths.max(), hi - lo > 0.05 {
                    self.problems.append(String(format: "The takes differ in length: all loop over the shortest (%.1f s).", lo))
                }
                self.current = au.takes.first { !ready.unplayable.contains($0.number) }?.number ?? 1
                self.connect(); self.applyGains(); self.loading = false
            } catch {
                guard let self, self.loadGeneration == token else { return }
                self.error = "The renders could not be opened: \(error.localizedDescription)"; self.loading = false
            }
        }
    }

    private func connect() {
        guard let fmt = files.compactMap({ $0 }).first?.processingFormat else { return }
        for (i, n) in nodes.enumerated() {
            engine.disconnectNodeOutput(n)
            engine.connect(n, to: engine.mainMixerNode, format: files[i]?.processingFormat ?? fmt)
            streams[i] = files[i].map { FilePlayback(node: n, file: $0) }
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
        for stream in streams.compactMap({ $0 }) { stream.stop() }
        let s = clock.carry(p ?? position, into: loop)
        let ls = loop?.start ?? 0, le = loop?.end ?? clock.length
        let start = AVAudioTime(hostTime: mach_absolute_time() + AVAudioTime.hostTime(forSeconds: 0.1))
        for stream in streams.compactMap({ $0 }) { stream.play(from: s, loopStart: ls, loopEnd: le, at: start) }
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
        loadTask?.cancel(); loadGeneration += 1; loading = false
        for stream in streams.compactMap({ $0 }) { stream.stop() }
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
        guard let clock, let ref = nodes.indices.first(where: { files[$0] != nil }).map({ nodes[$0] }),
              let t = ref.lastRenderTime, let p = ref.playerTime(forNodeTime: t), p.sampleTime >= 0 else { return }
        position = clock.position(elapsed: Double(p.sampleTime) / p.sampleRate, start: startPosition, loop: loop)
    }

}
