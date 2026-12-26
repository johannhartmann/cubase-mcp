// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Synchronized A/B playback (issue #13): both renders play at the same time in one engine, looped from the same
// start; switching only changes which one is audible, so there is no drift and no restart. Level matching is a
// playback gain; the files are never changed. A third player holds B minus A for aligned material.
import AVFoundation
import CompanionCore
import Foundation

@MainActor
final class ABPlayer: ObservableObject {
    enum Side: String { case a = "A", b = "B", difference = "B − A" }

    @Published var side: Side = .a
    @Published var playing = false
    @Published var position: Double = 0 // seconds into the loop
    @Published var length: Double = 0
    @Published var error: String?
    @Published var match: LevelMatch?
    @Published var matching = true { didSet { applyGains() } }
    @Published var differenceNote = ""
    @Published var peaksA: [Float] = []
    @Published var peaksB: [Float] = []

    private let engine = AVAudioEngine()
    private let nodes = [AVAudioPlayerNode(), AVAudioPlayerNode(), AVAudioPlayerNode()]
    private var files: [AVAudioFile?] = [nil, nil, nil]
    private var streams: [FilePlayback?] = [nil, nil, nil]
    private var prepared: ComparisonFiles?
    private var loadTask: Task<ComparisonFiles, Error>?
    private var loadGeneration = 0
    @Published var loading = false
    private var metricsA: Metrics?
    private var metricsB: Metrics?
    private var timer: Timer?
    private var configObserver: NSObjectProtocol?

    init() {
        for n in nodes { engine.attach(n) }
        // a device change (headphones in or out) stops the engine: reconnect and carry on from the start
        configObserver = NotificationCenter.default.addObserver(forName: .AVAudioEngineConfigurationChange, object: engine, queue: .main) { [weak self] _ in
            Task { @MainActor in
                guard let self, !self.loading else { return }
                let was = self.playing
                self.stop()
                self.connect()
                if was { self.play() }
            }
        }
    }

    func load(a: String, b: String, metricsA: Metrics?, metricsB: Metrics?) {
        stop()
        error = nil
        self.metricsA = metricsA
        self.metricsB = metricsB
        loadTask?.cancel()
        loadGeneration += 1
        let token = loadGeneration
        files = [nil, nil, nil]; streams = [nil, nil, nil]; prepared = nil
        peaksA = []; peaksB = []; length = 0; loading = true
        let permitted = (metricsA == nil || metricsB == nil) ? true : differenceAllowed(metricsA!, metricsB!).0
        let task = Task.detached(priority: .userInitiated) { try ComparisonFiles(a: a, b: b, differenceAllowed: permitted) }
        loadTask = task
        Task { [weak self] in
            do {
                let ready = try await task.value
                guard let self, self.loadGeneration == token else { return }
                self.prepared = ready; self.files = [ready.a, ready.b, ready.difference]
                self.length = max(Double(ready.a.length) / ready.a.processingFormat.sampleRate, Double(ready.b.length) / ready.b.processingFormat.sampleRate)
                self.peaksA = ready.peaksA; self.peaksB = ready.peaksB
                let ma = metricsA ?? Metrics(lufs: nil, truePeak: nil, seconds: Double(ready.a.length) / ready.a.processingFormat.sampleRate, sampleRate: ready.a.processingFormat.sampleRate)
                let mb = metricsB ?? Metrics(lufs: nil, truePeak: nil, seconds: Double(ready.b.length) / ready.b.processingFormat.sampleRate, sampleRate: ready.b.processingFormat.sampleRate)
                let (ok, why) = differenceAllowed(ma, mb)
                if !ok { self.files[2] = nil }
                self.differenceNote = self.files[2] != nil ? "" : (ok ? "different formats" : why)
                self.connect(); self.applyGains(); self.loading = false
            } catch {
                guard let self, self.loadGeneration == token else { return }
                self.error = "The renders could not be opened: \(error.localizedDescription)"
                self.loading = false
            }
        }
    }

    private func connect() {
        guard let fmt = files[0]?.processingFormat else { return }
        for (i, n) in nodes.enumerated() {
            engine.disconnectNodeOutput(n)
            engine.connect(n, to: engine.mainMixerNode, format: files[i]?.processingFormat ?? fmt)
            streams[i] = files[i].map { FilePlayback(node: n, file: $0) }
        }
    }

    private func applyGains() {
        match = (metricsA != nil && metricsB != nil) ? matchLevels(metricsA!, metricsB!, enabled: matching) : nil
        let ga = dbToGain(match?.gainA ?? 0), gb = dbToGain(match?.gainB ?? 0)
        nodes[0].volume = side == .a ? ga : 0
        nodes[1].volume = side == .b ? gb : 0
        nodes[2].volume = side == .difference ? 1 : 0
    }

    func select(_ s: Side) {
        if s == .difference && files[2] == nil { return }
        side = s
        applyGains()
    }

    func toggle() { select(side == .a ? .b : .a) }

    func play() {
        guard !loading, files[0] != nil, files[1] != nil else { return }
        do {
            if !engine.isRunning { try engine.start() }
        } catch {
            self.error = "No audio output: \(error.localizedDescription)"
            return
        }
        // all three start at the same host time, looped: switching never re-syncs
        let start = AVAudioTime(hostTime: mach_absolute_time() + AVAudioTime.hostTime(forSeconds: 0.1))
        for stream in streams.compactMap({ $0 }) {
            stream.play(from: 0, loopStart: 0, loopEnd: Double(stream.file.length) / stream.file.processingFormat.sampleRate, at: start)
        }
        playing = true
        applyGains()
        timer?.invalidate()
        timer = Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.tick() }
        }
    }

    func stop() {
        loadTask?.cancel(); loadGeneration += 1; loading = false
        for stream in streams.compactMap({ $0 }) { stream.stop() }
        timer?.invalidate()
        timer = nil
        playing = false
        position = 0
    }

    private func tick() {
        guard let t = nodes[0].lastRenderTime, let p = nodes[0].playerTime(forNodeTime: t), length > 0 else { return }
        position = (Double(p.sampleTime) / p.sampleRate).truncatingRemainder(dividingBy: length)
    }

}
