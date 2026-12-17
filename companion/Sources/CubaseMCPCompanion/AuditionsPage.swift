// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Auditions (#51): the takes an assistant prepared with audition_takes, played blind and in sync like the A/B player
// on Listen. Letters only until the musician picks; the pick (with an optional ranking and notes) is written where
// audition_takes reads it, and only then the page shows which take was which.
import AppKit
import CompanionCore
import SwiftUI

struct AuditionsPage: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var player = TakesPlayer()
    @StateObject private var uiSelected = Box<String?>(nil)

    /** the chosen one, else the newest waiting for a choice, else the newest */
    var current: Audition? {
        model.auditions.first { $0.id == uiSelected.v } ?? model.auditions.first { $0.isPending } ?? model.auditions.first
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if let e = model.auditionsError { Label(e, systemImage: "exclamationmark.triangle").font(.callout).fixedSize(horizontal: false, vertical: true) }
            if model.auditions.count > 1 {
                Picker("Audition", selection: Binding(get: { current?.id ?? "" }, set: { uiSelected.v = $0 })) {
                    ForEach(model.auditions) { a in Text(Self.title(a)).lineLimit(1).tag(a.id) }
                }
            }
            if let au = current {
                AuditionView(au: au, player: player)
            } else {
                VStack(alignment: .leading, spacing: 4) {
                    Text("No auditions yet.").font(.callout.bold())
                    Text("Ask your assistant to compare several takes blind, for example “Make three variations of the bass in the chorus and let me pick one blind.” It renders them and prepares an audition (audition_takes); it shows up here. You hear the takes as A, B, C … and see what they are only after you pick.")
                        .font(.callout).fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .onKeyPress { press in
            // typing in the ranking or the notes is not a key for the player
            if NSApp.keyWindow?.firstResponder is NSTextView { return .ignored }
            guard let au = current, player.length > 0 else { return .ignored }
            var player_au = au
            player_au.current = player.current
            let chars = press.key == .leftArrow ? "[" : press.key == .rightArrow ? "]" : press.characters
            switch player_au.key(chars) {
            case .select(let n): player.select(n)
            case .playPause: player.playing ? player.stop() : player.play()
            case .loopIn: player.setLoopStart()
            case .loopOut: player.setLoopEnd()
            case .loopClear: player.clearLoop()
            case nil: return .ignored
            }
            return .handled
        }
        .onDisappear { player.stop() }
    }

    static func title(_ a: Audition) -> String {
        let when = a.created.count >= 16 ? String(a.created.dropFirst(11).prefix(5)) : a.created
        let state = a.choice.map { "picked \(auditionLetter($0.take))" } ?? (a.blind && !a.revealed ? "waiting for your pick" : "open")
        return "\(when) · \(a.takes.count) takes\(a.blind ? ", blind" : "") · \(state)"
    }
}

struct AuditionView: View {
    @EnvironmentObject var model: AppModel
    let au: Audition
    @ObservedObject var player: TakesPlayer
    @StateObject private var uiRanking = Box<String>("")
    @StateObject private var uiNotes = Box<String>("")
    @StateObject private var uiConfirm = Box<Bool>(false)
    @StateObject private var uiError = Box<String?>(nil)

    var hidden: Bool { au.blind && !au.revealed }
    var loadKey: String { au.id + "|" + au.takes.map { model.takeRevisions[$0.file] ?? "" }.joined(separator: ",") }
    var letters: String { "\(auditionLetter(1))–\(auditionLetter(au.takes.count))" }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("\(au.takes.count) takes\(au.blind ? ", blind" : "") · \(au.id)").bold()
            if let p = au.passage {
                Label(p, systemImage: "music.note.list").font(.callout).lineLimit(2).truncationMode(.middle)
                    .help("What every take renders: project, tracks and range").accessibilityLabel("Passage: \(p)")
            }
            Text(statusText).font(.callout).fixedSize(horizontal: false, vertical: true)
            if au.blind && au.revealed && au.choice == nil {
                Label("Your assistant revealed the takes already: this is no longer blind.", systemImage: "eye").font(.caption)
            }
            if let r = au.choiceRefused, au.choice == nil {
                Label("Your earlier pick was not taken: \(r).", systemImage: "exclamationmark.triangle").font(.caption).fixedSize(horizontal: false, vertical: true)
            }
            ForEach(au.notes + player.problems, id: \.self) { Label($0, systemImage: "exclamationmark.circle").font(.caption).fixedSize(horizontal: false, vertical: true) }
            if !au.levelNote.isEmpty { Text(au.levelNote).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }

            PlayheadBar(player: player)
            HStack {
                Button(player.playing ? "Stop" : "Play") { player.playing ? player.stop() : player.play() }.keyboardShortcut(.space, modifiers: [])
                    .disabled(player.length == 0)
                Picker("Hear", selection: Binding(get: { player.current }, set: { player.select($0) })) {
                    ForEach(au.takes, id: \.number) { t in
                        Text(hidden ? t.letter : au.displayName(t.number)).tag(t.number)
                    }
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .accessibilityLabel("Take heard")
                Toggle("Match loudness", isOn: $player.matching).toggleStyle(.checkbox)
                    .help("Each take at the gain audition_takes matched: the louder ones turned down to the quietest, never up.")
            }
            HStack {
                Button("Loop start") { player.setLoopStart() }.help("Loop from the playhead (I)")
                Button("Loop end") { player.setLoopEnd() }.help("Loop up to the playhead (O)")
                Button("Whole passage") { player.clearLoop() }.disabled(player.loop == nil).help("Loop all of it again (L)")
            }
            .controlSize(.small)
            .disabled(player.length == 0)
            if let e = player.error { Text(e).font(.callout) }
            Text("Keys: \(letters) or 1–\(au.takes.count) choose, ← → step, Space play/stop, I and O set the loop, L loops all. All takes play in sync; switching keeps the position.")
                .font(.caption2).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                .onAppear { load() }
                .onChange(of: loadKey) { _, _ in load() }

            if au.choice == nil { choosing } else { revealed }
        }
    }

    var statusText: String {
        guard let c = au.choice else {
            return hidden ? "Listen and pick the take you like best. What each take is shows after your pick."
                          : "Listen and pick the take you like best."
        }
        return c.by == "companion" || c.by.lowercased().contains("companion")
            ? "You picked \(auditionLetter(c.take))." : "Picked \(auditionLetter(c.take)) through \(c.by)."
    }

    @ViewBuilder var choosing: some View {
        let pick = player.current
        VStack(alignment: .leading, spacing: 4) {
            TextField("Ranking, best first (optional), e.g. \(auditionLetter(min(2, au.takes.count))) \(auditionLetter(1))", text: $uiRanking.v)
            TextField("Notes for your assistant (optional)", text: $uiNotes.v)
        }
        .textFieldStyle(.roundedBorder)
        HStack {
            Button("Pick \(auditionLetter(pick))…") { uiConfirm.v = true }
                .disabled(player.unplayable.contains(pick) || player.length == 0)
                .help("Picks the take you hear now")
                .confirmationDialog("Pick take \(auditionLetter(pick))?", isPresented: $uiConfirm.v) {
                    Button("Pick \(auditionLetter(pick))") {
                        uiError.v = model.choose(au.id, take: pick, ranking: uiRanking.v, notes: uiNotes.v)
                        if uiError.v == nil { player.stop() }
                    }
                } message: {
                    Text("Your assistant reads the pick with audition_takes and can keep that take.\(hidden ? " The names show once Cubase MCP has checked that you heard exactly the prepared takes." : "") One pick per audition.")
                }
            Spacer()
        }
        if let e = uiError.v { Text(e).font(.callout).fixedSize(horizontal: false, vertical: true) }
    }

    @ViewBuilder var revealed: some View {
        if let c = au.choice, hidden {
            Text("Picked \(auditionLetter(c.take)). The names show once Cubase MCP has checked the pick against the prepared takes: "
                 + "right away while Cubase runs, otherwise with your assistant's next audition_takes call.")
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        } else if let c = au.choice {
            Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 2) {
                GridRow { Text("Take").bold(); Text("Was").bold(); Text("Loudness").bold(); Text("Rank").bold() }
                ForEach(au.takes, id: \.number) { t in
                    GridRow {
                        Text(t.letter + (t.number == c.take ? " ★" : "")).accessibilityLabel(t.number == c.take ? "\(t.letter), your pick" : t.letter)
                        Text((t.label ?? "–") + (t.candidate.map { " (\($0))" } ?? "")).lineLimit(1).truncationMode(.middle)
                        Text(t.silent ? "silent" : t.lufs.map { String(format: "%.1f LUFS", $0) } ?? "–")
                        Text(c.ranking.firstIndex(of: t.number).map { "\($0 + 1)" } ?? "–")
                    }
                }
            }
            .font(.caption)
            .accessibilityElement(children: .contain)
            if !c.notes.isEmpty { Text("Notes: \(c.notes)").font(.caption).fixedSize(horizontal: false, vertical: true) }
            Text(au.choicePending
                 ? "Saved. Tell your assistant you picked \(auditionLetter(c.take)) in audition \(au.id): it reads the pick with audition_takes status and can keep that take."
                 : "Your assistant's next audition_takes call has read the pick; it can keep that take now.")
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
    }

    func load() {
        guard player.loadedKey != loadKey else { return }
        player.load(au, revisions: model.takeRevisions, key: loadKey)
    }
}

/** the passage as a neutral bar (no waveform: in a blind audition its shape would tell the takes apart), the loop
 *  range and the playhead; click to move the playhead */
struct PlayheadBar: View {
    @ObservedObject var player: TakesPlayer

    func fmt(_ s: Double) -> String { String(format: "%d:%04.1f", Int(s) / 60, s.truncatingRemainder(dividingBy: 60)) }

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            GeometryReader { g in
                let w = g.size.width, len = max(player.length, 0.001)
                ZStack(alignment: .leading) {
                    RoundedRectangle(cornerRadius: 3).fill(Color.secondary.opacity(0.25))
                    if let l = player.loop {
                        Rectangle().fill(Color.accentColor.opacity(0.35))
                            .frame(width: w * (l.end - l.start) / len).offset(x: w * l.start / len)
                    }
                    Rectangle().fill(Color.primary).frame(width: 2).offset(x: w * min(player.position, len) / len)
                }
                .contentShape(Rectangle())
                .gesture(SpatialTapGesture().onEnded { e in player.seek(Double(e.location.x / max(w, 1)) * player.length) })
            }
            .frame(height: 22)
            Text("\(fmt(player.position)) of \(fmt(player.length))" + (player.loop.map { " · loop \(fmt($0.start))–\(fmt($0.end))" } ?? ""))
                .font(.caption2.monospacedDigit()).foregroundStyle(.secondary)
        }
        .accessibilityElement()
        .accessibilityLabel("Playhead at \(fmt(player.position)) of \(fmt(player.length))\(player.loop.map { ", looping \(fmt($0.start)) to \(fmt($0.end))" } ?? "")")
    }
}
