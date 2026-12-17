// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Listen (#13, #14): render A, let the assistant change something, render B, compare at matched loudness, then
// Keep or Revert. Also the demo song (#20).
import AppKit
import CompanionCore
import SwiftUI
import UniformTypeIdentifiers

struct ListenPage: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var player = ABPlayer()
    @StateObject private var uiFrom = Box<String>("")
    @StateObject private var uiTo = Box<String>("")
    @StateObject private var uiTracks = Box<String>("")
    @StateObject private var uiRange = Box<String>("custom") // RangeChoice.id or "custom"
    @StateObject private var uiSelected = Box<String?>(nil)
    @StateObject private var uiRevertLines = Box<[String]>([])
    @StateObject private var uiConfirmRevert = Box<Bool>(false)

    var current: Comparison? { model.comparisons.first { $0.id == uiSelected.v } ?? model.comparisons.first }
    var typing: Bool { NSApp.keyWindow?.firstResponder is NSTextView }
    var choices: [RangeChoice] { RangeOptions.choices(summary: model.summary, selection: model.selection) }
    var tracks: [String] { uiTracks.v.split(separator: ",").map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty } }
    var preview: RenderPreview {
        RenderPreview.make(project: model.projectName, choice: choices.first { $0.id == uiRange.v }, typedFrom: uiFrom.v, typedTo: uiTo.v,
                           tracks: tracks, summary: model.summary)
    }

    /** the Chorus preset only in the demo project; elsewhere nothing is chosen for you */
    func presetRange() {
        let chorus = RangeOptions.isDemo(model.summary) ? choices.first { $0.kind == .marker && $0.label.hasPrefix("Chorus ") } : nil
        uiRange.v = chorus?.id ?? "custom"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            // what A will be: a range from the project or typed, the tracks, and the result shown before rendering (#39)
            HStack {
                Picker("Range", selection: $uiRange.v) {
                    Text("Type a range").tag("custom")
                    ForEach(choices) { c in Text(c.label).lineLimit(1).truncationMode(.middle).tag(c.id) }
                }
                .help("Locators, the selected parts and the cycle markers of the open project, or a range you type.")
                Button { Task { await model.refreshRange() } } label: { Image(systemName: "arrow.clockwise") }
                    .buttonStyle(.borderless).help("Read locators, selection and markers again").accessibilityLabel("Refresh range choices")
                    .disabled(!model.state.isReady)
            }
            if uiRange.v == "custom" || !choices.contains(where: { $0.id == uiRange.v }) {
                HStack {
                    TextField("From (bar, 9.1.1.0, marker:Name)", text: $uiFrom.v).frame(width: 190).accessibilityLabel("Range start")
                    TextField("To", text: $uiTo.v).accessibilityLabel("Range end")
                }
                .textFieldStyle(.roundedBorder)
            }
            TextField("Only these tracks (optional, comma separated)", text: $uiTracks.v).textFieldStyle(.roundedBorder)
                .accessibilityLabel("Only these tracks, comma separated; empty for the whole mix")
            let p = preview
            VStack(alignment: .leading, spacing: 2) {
                Text(p.line).font(.callout.bold()).lineLimit(2).truncationMode(.middle).help(p.line)
                ForEach(p.problems, id: \.self) { Label($0, systemImage: "exclamationmark.triangle").font(.caption).fixedSize(horizontal: false, vertical: true) }
            }
            .accessibilityElement(children: .combine)
            HStack {
                Button("Render A (before)") { model.startComparison(p) }
                    .disabled(!model.state.isReady || model.busy != nil || !p.ok)
                    .help("Renders exactly what is shown above. Renders are copied out of the render cache, so they stay while you compare.")
                Spacer()
                if RangeOptions.isDemo(model.summary) {
                    Button("Check Demo Keys") { model.checkDemoKeys() }
                        .help("Reads Demo Keys: are the 24 chorus notes at 60 (edited) or 85 (as built or reverted)?")
                }
                Button("Demo song…") { Task { await model.buildDemo() } }
                    .disabled(!model.state.isReady || model.busy != nil)
                    .help("Checks that the open project is empty, then builds a 16-bar song with stock Cubase instruments in it.")
                if model.demoCheckFailed {
                    Button("Retry check") { Task { await model.buildDemo() } }.disabled(model.busy != nil)
                }
            }
            if let c = current { ComparisonView(c: c, player: player, revertLines: $uiRevertLines.v, confirmRevert: $uiConfirmRevert.v) }
            if model.comparisons.count > 1 {
                Picker("Comparison", selection: Binding(get: { current?.id ?? "" }, set: { uiSelected.v = $0 })) {
                    ForEach(model.comparisons) { c in Text("\(c.projectName) \(c.from)–\(c.to) · \(c.status.rawValue)").lineLimit(1).tag(c.id) }
                }
            }
            ReferencesSection()
            ForEach(model.demoLog, id: \.self) { Text($0).font(.caption) }
            if model.comparisons.isEmpty {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Try with the demo song:").font(.subheadline)
                    ForEach(DemoSong.prompts, id: \.prompt) { p in
                        VStack(alignment: .leading, spacing: 1) {
                            Text("“\(p.prompt)”").font(.caption.bold()).textSelection(.enabled)
                            Text("Listen for: \(p.hear)").font(.caption)
                            Text("Check: \(p.verify)").font(.caption).foregroundStyle(.secondary)
                        }
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityElement(children: .combine)
                    }
                }
            }
        }
        .onAppear {
            if uiRange.v == "custom" { presetRange() }
            Task { await model.refreshRange() }
        }
        .onChange(of: model.summaryProject) { _, _ in presetRange() } // another project: its own choices, flagged by the preview
        // player keys, but never while typing in a field (a track named "Bass" would switch to B)
        .onKeyPress("a") { typing ? .ignored : { player.select(.a); return .handled }() }
        .onKeyPress("b") { typing ? .ignored : { player.select(.b); return .handled }() }
        .onKeyPress("d") { typing ? .ignored : { player.select(.difference); return .handled }() }
        .onKeyPress(.space) { typing ? .ignored : { player.playing ? player.stop() : player.play(); return .handled }() }
        .onDisappear { player.stop() }
    }
}

struct ComparisonView: View {
    @EnvironmentObject var model: AppModel
    let c: Comparison
    @ObservedObject var player: ABPlayer
    @Binding var revertLines: [String]
    @Binding var confirmRevert: Bool
    @StateObject private var uiLoadedFor = Box<String>("")

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("\(c.projectName): \(c.mode ?? (c.tracks.isEmpty ? "whole mix" : "only " + c.tracks.joined(separator: ", "))), \(c.from) – \(c.to)")
                .bold().lineLimit(2).truncationMode(.middle).help("\(c.projectName) \(c.from) – \(c.to) \(c.tracks.joined(separator: ", "))")
            if c.projectId != model.projectId && [.waitingForEdit, .readyToRenderB, .ready, .bFailed].contains(c.status) {
                Label("Another project is open: B and Revert need \(c.projectName).", systemImage: "exclamationmark.triangle").font(.caption)
            }
            Text(statusText).font(.callout).fixedSize(horizontal: false, vertical: true)
            if [.waitingForEdit, .readyToRenderB].contains(c.status), !c.changeSetNames.isEmpty {
                Text("Changes since A (already applied in Cubase): " + c.changeSetNames.joined(separator: ", ")).font(.caption).fixedSize(horizontal: false, vertical: true)
            }
            if ![.waitingForEdit, .readyToRenderB].contains(c.status), c.reviewed != nil || !c.changeSetNames.isEmpty {
                Text((c.status == .bFailed ? "Changes since A (not heard): " : "Heard in B – Revert takes back exactly these: ") + (c.revertTargetNames.isEmpty ? "none" : c.revertTargetNames.joined(separator: ", ")))
                    .font(.caption).fixedSize(horizontal: false, vertical: true)
            }
            if let later = c.laterNames, !later.isEmpty {
                Text("Made after B, not heard, left alone by Revert: " + later.joined(separator: ", ")).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            ForEach((c.unresolved ?? []) + (c.notes ?? []), id: \.self) { Label($0, systemImage: "exclamationmark.circle").font(.caption).fixedSize(horizontal: false, vertical: true) }
            if let m = c.message { Text(m).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
            if c.aMetrics?.silent == true && [.waitingForEdit, .readyToRenderB].contains(c.status) {
                Button("Render A again") { model.renderAAgain(c.id) }.disabled(model.busy != nil)
                    .help("After checking that the instruments have loaded in Cubase")
            }
            if c.status == .readyToRenderB || c.status == .bFailed || (c.status == .ready && (c.message != nil || !(c.laterNames ?? []).isEmpty)) {
                HStack {
                    Button(c.status == .bFailed ? "Retry B" : "Render B (after)") { model.renderB(c.id) }.disabled(model.busy != nil)
                    if c.status == .bFailed {
                        Button("Review and revert…") { confirmRevert = true }
                            .confirmationDialog("Take back \(c.revertTargetNames.joined(separator: ", "))?", isPresented: $confirmRevert) {
                                Button("Revert") { Task { revertLines = await model.revertComparison(c.id) } }
                            } message: {
                                Text("B was not rendered, so these were not heard. Edits made by hand since stay; values changed again since are listed as conflicts.")
                            }
                    }
                }
            }
            if c.status == .ready || c.status == .kept || c.status == .reverted || c.status == .partlyReverted, let b = c.bFile {
                if let r = c.bRevision {
                    Text("B: revision \(r)\(c.bRenderedAt.map { ", rendered " + DateFormatter.localizedString(from: $0, dateStyle: .none, timeStyle: .short) } ?? "")\(c.bError != nil ? " (the newest render failed)" : "")")
                        .font(.caption2).foregroundStyle(.secondary)
                }
                MetricsTable(a: c.aMetrics, b: c.bMetrics)
                Waveforms(player: player)
                HStack {
                    Button(player.playing ? "Stop" : "Play") { player.playing ? player.stop() : player.play() }.keyboardShortcut(.space, modifiers: [])
                    Picker("Hear", selection: Binding(get: { player.side }, set: { player.select($0) })) {
                        Text("A").tag(ABPlayer.Side.a)
                        Text("B").tag(ABPlayer.Side.b)
                        Text("B − A").tag(ABPlayer.Side.difference)
                    }
                    .pickerStyle(.segmented).frame(width: 170)
                    Toggle("Match loudness", isOn: $player.matching).toggleStyle(.checkbox)
                }
                Text((player.match?.note ?? "") + (player.differenceNote.isEmpty ? "" : " No B − A: \(player.differenceNote)."))
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                if let e = player.error { Text(e).font(.callout) }
                Text("Keys: A, B, D (difference), Space (play/stop). Both play in sync; switching does not restart.").font(.caption2).foregroundStyle(.secondary)
                    .onAppear { load(b) }
                    .onChange(of: c.bFile) { _, nb in if let nb { load(nb) } }
                if c.status == .ready {
                    HStack {
                        Button("Keep B") { model.keep(c.id) }
                        Button("Revert to A…") { confirmRevert = true }
                            .confirmationDialog("Take back \(c.revertTargetNames.joined(separator: ", "))?", isPresented: $confirmRevert) {
                                Button("Revert") { Task { revertLines = await model.revertComparison(c.id) } }
                            } message: {
                                Text("Exactly the changes heard in B. Later changes and edits made by hand since stay; values changed again since are left alone and listed as conflicts.")
                            }
                        Spacer()
                        Button("Save B as…") { save(b) }
                    }
                }
            }
            // what a revert did, per change: also after a revert from a failed B, when there is no B to show (#31)
            RevertLines(lines: revertLines)
            HStack {
                Spacer()
                Button("Delete comparison") { player.stop(); model.deleteComparison(c.id) }.controlSize(.small)
                    .help("Moves this comparison's copies of the renders to the Trash. The project is not touched.")
            }
        }
    }

    var statusText: String {
        switch c.status {
        case .waitingForEdit: return "A is rendered. Ask your assistant for the change now."
        case .readyToRenderB: return "Changes arrived. Render B to compare."
        case .ready: return "Compare A and B, then keep B or go back to A."
        case .bFailed: return "B failed to render. Retry it, or review and revert the changes since A."
        case .kept: return "Kept B."
        case .reverted: return "Reverted to A."
        case .partlyReverted: return "Partly reverted."
        case .projectGone: return "The project was closed."
        }
    }

    /** every B revision has its own path: a new render reloads the player, waveform and difference (#32) */
    func load(_ b: String) {
        let key = "\(c.id)|\(b)|\(c.bRevision ?? 0)"
        guard uiLoadedFor.v != key else { return }
        uiLoadedFor.v = key
        player.load(a: c.aFile, b: b, metricsA: c.aMetrics, metricsB: c.bMetrics)
    }

    func save(_ path: String) {
        let panel = NSSavePanel()
        panel.nameFieldStringValue = "\(c.projectName) \(c.from)-\(c.to) B.wav"
        if panel.runModal() == .OK, let url = panel.url {
            try? FileManager.default.copyItem(at: URL(fileURLWithPath: path), to: url)
        }
    }
}

struct MetricsTable: View {
    let a: Metrics?
    let b: Metrics?
    func f(_ v: Double?, _ unit: String) -> String { v.map { String(format: "%.1f %@", $0, unit) } ?? "–" }
    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 2) {
            GridRow { Text(""); Text("A").bold(); Text("B").bold() }
            GridRow { Text("Loudness"); Text(f(a?.lufs, "LUFS")); Text(f(b?.lufs, "LUFS")) }
            GridRow { Text("True peak"); Text(f(a?.truePeak, "dBTP")); Text(f(b?.truePeak, "dBTP")) }
            GridRow { Text("Range"); Text(f(a?.lra, "LU")); Text(f(b?.lra, "LU")) }
            GridRow { Text("Correlation"); Text(a?.correlation.map { String(format: "%.2f", $0) } ?? "–"); Text(b?.correlation.map { String(format: "%.2f", $0) } ?? "–") }
        }
        .font(.caption)
        .accessibilityElement(children: .contain)
    }
}

struct Waveforms: View {
    @ObservedObject var player: ABPlayer
    var body: some View {
        VStack(spacing: 2) {
            wave(player.peaksA, label: "A", active: player.side == .a)
            wave(player.peaksB, label: "B", active: player.side == .b)
        }
        .frame(height: 64)
        .overlay(alignment: .leading) {
            GeometryReader { g in
                Rectangle().fill(Color.primary).frame(width: 1)
                    .offset(x: player.length > 0 ? g.size.width * player.position / player.length : 0)
            }
            .accessibilityHidden(true)
        }
        .accessibilityElement()
        .accessibilityLabel("Waveforms of A and B, playing \(player.side.rawValue)")
    }

    func wave(_ peaks: [Float], label: String, active: Bool) -> some View {
        Canvas { ctx, size in
            guard !peaks.isEmpty else { return }
            let w = size.width / CGFloat(peaks.count)
            for (i, p) in peaks.enumerated() {
                let h = max(1, CGFloat(p) * size.height)
                ctx.fill(Path(CGRect(x: CGFloat(i) * w, y: (size.height - h) / 2, width: max(1, w - 0.5), height: h)),
                         with: .color(active ? .accentColor : .secondary.opacity(0.5)))
            }
        }
        .overlay(alignment: .topLeading) { Text(label).font(.caption2.bold()).padding(2) }
    }
}

/** what a revert did, one line per change: a short list as it is, a long one summed up and scrollable, so the
 *  popover keeps its size and the buttons stay reachable (#39) */
struct RevertLines: View {
    let lines: [String]
    static let shown = 6

    var conflicts: Int { lines.filter { $0.localizedCaseInsensitiveContains("conflict") }.count }

    var body: some View {
        if lines.count <= Self.shown {
            ForEach(lines, id: \.self) { Text($0).font(.caption).fixedSize(horizontal: false, vertical: true) }
        } else {
            VStack(alignment: .leading, spacing: 2) {
                Text("\(lines.count) changes\(conflicts > 0 ? ", \(conflicts) left as they are (conflicts)" : "")").font(.caption.bold())
                ScrollView {
                    VStack(alignment: .leading, spacing: 2) {
                        ForEach(Array(lines.enumerated()), id: \.offset) { _, l in
                            Text(l).font(.caption).lineLimit(3).truncationMode(.middle).frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                }
                .frame(height: 120)
                .accessibilityLabel("What the revert did, \(lines.count) lines")
            }
        }
    }
}

/** a reference recording the assistant may hear excerpts of (issue #77): chosen here, for the open project, revocable */
struct ReferencesSection: View {
    @EnvironmentObject var model: AppModel
    @StateObject private var uiList = Box<[ReferenceEntry]>([])
    @StateObject private var uiError = Box<String?>(nil)
    let files = ReferenceFiles()

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Text("Reference for your assistant").font(.subheadline)
                Spacer()
                Button("Choose…") { choose() }.disabled(model.projectId.isEmpty)
                    .help("A WAV or AIFF file your assistant may hear excerpts of while this project is open")
            }
            Text("Your assistant gets an id, not the file: with it, it can ask for excerpts of up to 30 s as audio it hears "
                 + "(only when it asks with media), while \(model.projectName.isEmpty ? "this project" : model.projectName) is open. "
                 + "Nothing is imported into the project. Remove it to revoke; a replaced file is refused.")
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            ForEach(uiList.v, id: \.id) { r in
                HStack {
                    VStack(alignment: .leading, spacing: 1) {
                        Text(r.label).font(.callout).lineLimit(1).truncationMode(.middle)
                        Text("\(r.id) · \(r.projectName)\(r.current ? "" : " · file replaced: choose it again")")
                            .font(.caption2).foregroundStyle(.secondary).textSelection(.enabled)
                    }
                    Spacer()
                    Button("Remove") { revoke(r.id) }.controlSize(.small).accessibilityLabel("Revoke reference \(r.label)")
                }
            }
            if let e = uiError.v { Text(e).font(.caption) }
        }
        .onAppear { if !model.simulated { uiList.v = files.load() } } // snapshots read no user files
    }

    func choose() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.wav, .aiff]
        panel.allowsMultipleSelection = false
        panel.message = "Choose a reference your assistant may hear excerpts of while \(model.projectName) is open"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try files.add(path: url.path, projectId: model.projectId, projectName: model.projectName)
            uiError.v = nil
        } catch {
            uiError.v = "\(error)"
        }
        uiList.v = files.load()
    }

    func revoke(_ id: String) {
        do { try files.revoke(id) } catch { uiError.v = "\(error)" }
        uiList.v = files.load()
    }
}
