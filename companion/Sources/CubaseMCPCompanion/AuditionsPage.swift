// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Auditions: takes an assistant prepared with audition_takes, played blind and in sync. Letters only until the musician picks; the pick (with an optional ranking and notes) is written where
// audition_takes reads it, and only then the page shows which take was which.
import AppKit
import CompanionCore
import SwiftUI

struct AuditionsPage: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var player = TakesPlayer()
    @StateObject private var uiSelected = Box<String?>(nil)

    var pending: [Audition] { model.auditions.filter { $0.isPending && $0.isRecent() } }

    /** Keep the active decision visible through confirmation; offer only pending auditions. */
    var current: Audition? {
        model.auditions.first { $0.id == uiSelected.v } ?? model.waitingAudition
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if let e = model.auditionsError { Label(e, systemImage: "exclamationmark.triangle").font(.callout).fixedSize(horizontal: false, vertical: true) }
            if pending.count > 1 {
                Picker(L("Comparison"), selection: Binding(get: { current?.id ?? "" }, set: { uiSelected.v = $0 })) {
                    ForEach(pending) { a in Text(Self.title(a)).lineLimit(1).tag(a.id) }
                }
            }
            if let au = current {
                AuditionView(au: au, player: player)
            } else {
                VStack(alignment: .leading, spacing: 4) {
                    Text(L("No blind comparison yet.")).font(.callout.bold())
                    Text(L("Ask your assistant for a few versions to choose from, for example “Make three variations of the bass in the chorus and let me pick one blind.” You hear them as A, B, C … and see which is which only after you picked."))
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
        .onAppear { if uiSelected.v == nil { uiSelected.v = current?.id } }
        .onDisappear { player.stop() }
    }

    static func title(_ a: Audition) -> String {
        let when = a.created.count >= 16 ? String(a.created.dropFirst(11).prefix(5)) : a.created
        let state = a.choice.map { L("picked %@", auditionLetter($0.take)) } ?? (a.blind && !a.revealed ? L("waiting for your pick") : L("open"))
        return "\(when) · " + L("%d takes", a.takes.count) + " · \(state)"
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
            Text(L("%d takes", au.takes.count) + (au.blind ? " · " + L("blind") : "")).font(.title3.bold())
            if let p = au.passage {
                Label(p, systemImage: "music.note.list").font(.callout).lineLimit(2).truncationMode(.middle)
                    .accessibilityLabel(L("Passage: %@", p))
            }
            Text(statusText).font(.callout).fixedSize(horizontal: false, vertical: true)
            if au.blind && au.revealed && au.choice == nil {
                Label(L("Your assistant has shown which take is which already: this is no longer blind."), systemImage: "eye").font(.caption)
            }
            if let r = au.choiceRefused, au.choice == nil {
                Label(L("Your earlier pick was not taken: %@.", r), systemImage: "exclamationmark.triangle").font(.caption).fixedSize(horizontal: false, vertical: true)
            }
            ForEach(au.notes + player.problems, id: \.self) { Label($0, systemImage: "exclamationmark.circle").font(.caption).fixedSize(horizontal: false, vertical: true) }
            if !au.levelNote.isEmpty { Text(au.levelNote).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }

            Divider().padding(.vertical, 6)
            PlayheadBar(player: player)
            HStack {
                Button(player.playing ? L("Stop") : L("Play")) { player.playing ? player.stop() : player.play() }.keyboardShortcut(.space, modifiers: [])
                    .disabled(player.length == 0)
                Picker(L("Hear"), selection: Binding(get: { player.current }, set: { player.select($0) })) {
                    ForEach(au.takes, id: \.number) { t in
                        Text(hidden ? t.letter : au.displayName(t.number)).tag(t.number)
                    }
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .accessibilityLabel(L("Take you hear"))
                Toggle(L("Same loudness"), isOn: $player.matching).toggleStyle(.checkbox)
                    .help(L("Plays the louder takes quieter, so you judge the music and not the level."))
            }
            HStack {
                Button(L("Loop from here")) { player.setLoopStart() }.help("I")
                Button(L("Loop to here")) { player.setLoopEnd() }.help("O")
                Button(L("Whole passage")) { player.clearLoop() }.disabled(player.loop == nil).help("L")
            }
            .controlSize(.small)
            .disabled(player.length == 0)
            if let e = player.error { Text(e).font(.callout) }
            Text(L("Keys: %@ or 1–%d choose, ← → next, Space play, I and O loop, L all. Switching keeps the position.", letters, au.takes.count))
                .font(.caption2).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                .onAppear { load() }
                .onChange(of: loadKey) { _, _ in load() }

            Divider().padding(.vertical, 6)
            if au.choice == nil { choosing } else { revealed }
        }
    }

    var statusText: String {
        guard let c = au.choice else {
            return hidden ? L("Listen and pick the one you like best. Which is which shows after your pick.")
                          : L("Listen and pick the one you like best.")
        }
        return c.by == "companion" || c.by.lowercased().contains("companion")
            ? L("You picked %@.", auditionLetter(c.take)) : L("%@ was picked by %@.", auditionLetter(c.take), c.by)
    }

    @ViewBuilder var choosing: some View {
        let pick = player.current
        VStack(alignment: .leading, spacing: 4) {
            Text(L("Your choice")).font(.headline).padding(.bottom, 3)
            TextField(L("Order, best first (optional), e.g. %@ %@", auditionLetter(min(2, au.takes.count)), auditionLetter(1)), text: $uiRanking.v)
            TextField(L("Notes for your assistant (optional)"), text: $uiNotes.v)
        }
        .textFieldStyle(.roundedBorder)
        HStack {
            Button(L("Take %@…", auditionLetter(pick))) { uiConfirm.v = true }.buttonStyle(.borderedProminent)
                .disabled(model.choosingAudition || player.unplayable.contains(pick) || player.length == 0)
                .help(L("Picks the take you hear now"))
                .confirmationDialog(L("Take %@?", auditionLetter(pick)), isPresented: $uiConfirm.v) {
                    Button(L("Take %@", auditionLetter(pick))) {
                        Task {
                            uiError.v = await model.choose(au.id, take: pick, ranking: uiRanking.v, notes: uiNotes.v)
                            if uiError.v == nil { player.stop() }
                        }
                    }
                } message: {
                    Text(L("Your assistant learns your pick and can keep that take. One pick per comparison."))
                }
            Spacer()
        }
        if let e = uiError.v { Text(e).font(.callout).fixedSize(horizontal: false, vertical: true) }
    }

    @ViewBuilder var revealed: some View {
        if let c = au.choice, hidden {
            Text(L("You picked %@. Which is which shows in a moment, once Cubase MCP has checked the pick.", auditionLetter(c.take)))
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        } else if let c = au.choice {
            Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 2) {
                GridRow { Text(L("Take")).bold(); Text(L("Was")).bold(); Text(L("Place")).bold() }
                ForEach(au.takes, id: \.number) { t in
                    GridRow {
                        Text(t.letter + (t.number == c.take ? " ★" : "")).accessibilityLabel(t.number == c.take ? L("%@, your pick", t.letter) : t.letter)
                        Text((t.label ?? "–") + (t.candidate.map { " (\($0))" } ?? "")).lineLimit(1).truncationMode(.middle)
                        Text(c.ranking.firstIndex(of: t.number).map { "\($0 + 1)" } ?? "–")
                    }
                }
            }
            .font(.caption)
            .accessibilityElement(children: .contain)
            if !c.notes.isEmpty { Text(L("Notes: %@", c.notes)).font(.caption).fixedSize(horizontal: false, vertical: true) }
            Text(au.choicePending
                 ? L("Saved. Tell your assistant that you picked %@.", auditionLetter(c.take))
                 : L("Your assistant knows your pick and can keep that take now."))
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
            Text(L("%@ of %@", fmt(player.position), fmt(player.length)) + (player.loop.map { " · " + L("loop %@–%@", fmt($0.start), fmt($0.end)) } ?? ""))
                .font(.caption2.monospacedDigit()).foregroundStyle(.secondary)
        }
        .accessibilityElement()
        .accessibilityLabel(L("Position %@ of %@", fmt(player.position), fmt(player.length)))
    }
}
