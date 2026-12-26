// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// companion-player-test: the Auditions player (TakesPlayer) without a screen, silent. Needs an audio output device,
// so it is not part of CI: scripts/build_companion.sh builds it, run <build>/companion/companion-player-test.
// Checks (#51): three takes play on one clock; a device change (the engine stops and is reconnected) goes on where
// it was; switching takes keeps the position.
import AVFoundation
import CompanionCore
import Foundation

var failures = 0
func check(_ ok: Bool, _ name: String, _ detail: String = "") {
    if !ok { failures += 1 }
    print((ok ? "ok   " : "FAIL ") + name + (detail.isEmpty ? "" : ": " + detail))
}

func writeTone(_ url: URL, freq: Double, seconds: Double) throws {
    let fmt = AVAudioFormat(standardFormatWithSampleRate: 48000, channels: 2)!
    let n = Int(seconds * 48000)
    let b = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: AudioFilePreparation.chunk)!
    let f = try AVAudioFile(forWriting: url, settings: fmt.settings)
    for start in stride(from: 0, to: n, by: Int(AudioFilePreparation.chunk)) {
        b.frameLength = AVAudioFrameCount(min(n - start, Int(AudioFilePreparation.chunk)))
        for c in 0..<2 {
            for i in 0..<Int(b.frameLength) { b.floatChannelData![c][i] = Float(0.2 * sin(2 * .pi * freq * Double(start + i) / 48000)) }
        }
        try f.write(from: b)
    }
}

func spin(_ seconds: Double) { RunLoop.main.run(until: Date().addingTimeInterval(seconds)) }

@main
struct PlayerTest {
    @MainActor static func main() {
        // no answer from the audio system (no output device, or a sandbox without access to it): say so, do not hang
        DispatchQueue.global().asyncAfter(deadline: .now() + 30) {
            print("FAIL no answer from the audio system within 30 s: run it where an audio output is reachable (not in a sandbox)")
            exit(2)
        }
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("companion-player-\(getpid())")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        var files: [String] = []
        for (k, f) in [440.0, 550.0, 660.0].enumerated() {
            let u = dir.appendingPathComponent("render-\(k).wav")
            do { try writeTone(u, freq: f, seconds: 4) } catch { check(false, "fixture", "\(error)"); exit(1) }
            files.append(u.path)
        }
        do {
            let prepared = try ComparisonFiles(a: files[0], b: files[0], differenceAllowed: true)
            check(prepared.peaksA.count == 400 && (prepared.peaksA.max() ?? 0) > 0.19, "waveform spans multiple bounded chunks")
            if let difference = prepared.difference {
                check(difference.length == prepared.a.length, "chunked difference keeps every frame, including the final partial chunk")
                let residual = try AudioFilePreparation.peaks(difference)
                check((residual.max() ?? 1) < 0.000001, "identical streams cancel across chunk boundaries")
            } else { check(false, "difference file created") }
        } catch { check(false, "chunked preparation", "\(error)") }
        var revs: [String: String] = [:]
        for f in files { revs[f] = renderRevision(f) }
        let record: JSON = ["id": "aud_t", "blind": true, "order": [2, 0, 1], "gain_db": [0.0, 0.0, 0.0],
                            "takes": files.map { ["file": $0, "revision": revs[$0]!] as JSON }]
        guard let au = try? Audition(record: record) else { check(false, "audition from a record"); exit(1) }
        let p = TakesPlayer()
        p.load(au, revisions: revs, key: "k")
        p.deviceChanged() // a device change during preparation must not discard the load
        let loadDeadline = Date().addingTimeInterval(10)
        while p.loading && Date() < loadDeadline { spin(0.02) }
        check(!p.loading, "asynchronous file preparation completes")
        p.silenceOutput()
        check(p.error == nil && p.length > 3.9 && p.unplayable.isEmpty, "three takes loaded on one clock", "\(p.error ?? "") length \(p.length)")
        p.play()
        spin(0.8)
        let before = p.position
        check(p.playing && before > 0.3, "playing: the position moves", "\(before)")
        p.select(3)
        spin(0.3)
        check(p.current == 3 && p.position > before, "switching takes keeps the position", "\(before) -> \(p.position)")
        let atChange = p.position
        p.deviceChanged()
        spin(0.6)
        check(p.playing && p.error == nil && p.position >= atChange - 0.05 && p.position < atChange + 1.5 && p.current == 3,
              "a device change reconnects and goes on where it was, with the same take", "\(atChange) -> \(p.position)")
        p.stop()
        let stopped = p.position
        p.deviceChanged()
        spin(0.3)
        check(!p.playing && abs(p.position - stopped) < 0.01, "a device change while stopped does not start playback", "\(stopped) -> \(p.position)")
        p.load(au, revisions: revs, key: "cancelled")
        p.stop()
        spin(0.1)
        check(!p.loading && !p.playing && p.length == 0, "cancelled preparation cannot publish a stale result")
        print("\(failures) failure(s)")
        exit(failures == 0 ? 0 : 1)
    }
}
