// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Listening to a change (#13, #14): the "before" kept earlier against the project as it is now, in sync and at the
// same loudness, then keep it or take it back. The "after" is rendered when it is first needed.
import AppKit
import CompanionCore
import SwiftUI
import UniformTypeIdentifiers

struct ListenView: View {
    @EnvironmentObject var model: AppModel
    let comparisonId: String
    let go: (Route) -> Void
    @StateObject private var player = ABPlayer()
    @StateObject private var uiLoadedFor = Box<String>("")
    @StateObject private var uiDetails = Box<Bool>(false)

    var c: Comparison? { model.comparisons.first { $0.id == comparisonId } }
    var typing: Bool { NSApp.keyWindow?.firstResponder is NSTextView }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            BackButton { player.stop(); go(.home) }
            if let c {
                content(c)
            } else {
                Text(L("This comparison is gone.")).foregroundStyle(.secondary)
            }
        }
        .onKeyPress("a") { typing ? .ignored : { player.select(.a); return .handled }() }
        .onKeyPress("b") { typing ? .ignored : { player.select(.b); return .handled }() }
        .onKeyPress("d") { typing ? .ignored : { player.select(.difference); return .handled }() }
        .onKeyPress(.space) { typing ? .ignored : { player.playing ? player.stop() : player.play(); return .handled }() }
        .onDisappear { player.stop() }
    }

    @ViewBuilder func content(_ c: Comparison) -> some View {
        let names = c.revertTargetNames.isEmpty ? c.changeSetNames : c.revertTargetNames
        VStack(alignment: .leading, spacing: 3) {
            Text(names.isEmpty ? L("Before and after") : names.joined(separator: ", ")).font(.title3.bold()).lineLimit(3)
            Text(c.projectName + " · " + rangeWords(c.from, c.to, c.tracks)).font(.callout).foregroundStyle(.secondary)
        }
        if c.projectId != model.projectId && [.readyToRenderB, .ready, .bFailed].contains(c.status) {
            Label(L("Open “%@” in Cubase to hear the “after” or take it back.", c.projectName), systemImage: "exclamationmark.triangle").font(.callout)
        }
        switch c.status {
        case .waitingForEdit:
            Text(L("Nothing has changed since the “before” was kept. Ask your assistant for the change.")).font(.callout)
        case .readyToRenderB:
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text(model.busy != nil ? L("Recording the “after”…") : L("Getting the “after” ready…")).font(.callout)
            }
            .onAppear { if model.busy == nil && c.projectId == model.projectId { model.renderB(c.id) } }
        case .bFailed:
            Text(L("The “after” could not be recorded. The change is still in the project.")).font(.callout)
            if let m = c.message { Text(m).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
            HStack {
                Button(L("Try again")) { model.renderB(c.id) }.disabled(model.busy != nil)
                Button(L("Take back…")) { go(.revertComparison(c.id)) }
            }
        case .projectGone:
            Text(L("The project was closed. The recordings stay, but nothing can be taken back from here.")).font(.callout)
        default:
            if let b = c.bFile { compare(c, b) }
        }
    }

    @ViewBuilder func compare(_ c: Comparison, _ b: String) -> some View {
        Picker(L("Hear"), selection: Binding(get: { player.side }, set: { player.select($0) })) {
            Text(L("Before")).tag(ABPlayer.Side.a)
            Text(L("After")).tag(ABPlayer.Side.b)
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .controlSize(.large)
        .accessibilityLabel(L("Hear before or after"))
        Waveforms(player: player)
        HStack(spacing: 10) {
            Button { player.playing ? player.stop() : player.play() } label: {
                Label(player.playing ? L("Stop") : L("Play"), systemImage: player.playing ? "stop.fill" : "play.fill")
            }
            .keyboardShortcut(.space, modifiers: [])
            .buttonStyle(.borderedProminent)
            Toggle(L("Same loudness"), isOn: $player.matching).toggleStyle(.checkbox)
                .help(L("Plays the louder one quieter, so you judge the change and not the level."))
            Spacer()
            if player.side == .difference {
                Text(L("Only the difference")).font(.caption).foregroundStyle(.secondary)
            }
        }
        if let note = player.match?.note, !note.isEmpty, player.matching {
            Text(Lang.german ? L("Played at the same loudness.") : note).font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
        if let e = player.error { Text(e).font(.callout) }
        if let later = c.laterNames, !later.isEmpty {
            Text(L("Changed again since (not in what you hear): %@", later.joined(separator: ", ")))
                .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
        DisclosureGroup(isExpanded: $uiDetails.v) {
            VStack(alignment: .leading, spacing: 6) {
                MetricsTable(a: c.aMetrics, b: c.bMetrics)
                Button(L("Hear only the difference (D)")) { player.select(.difference) }
                    .disabled(!player.differenceNote.isEmpty).controlSize(.small)
                if !player.differenceNote.isEmpty { Text(player.differenceNote).font(.caption).foregroundStyle(.secondary) }
                Text(L("Keys: A before, B after, D difference, Space play.")).font(.caption2).foregroundStyle(.secondary)
            }
            .padding(.top, 4)
        } label: { Text(L("Measurements")).font(.callout) }
        .onAppear { load(c, b) }
        .onChange(of: c.bFile) { _, nb in if let nb { load(c, nb) } }

        if c.status == .ready {
            HStack {
                Button(L("Keep")) { player.stop(); model.keep(c.id); go(.home) }.buttonStyle(.borderedProminent)
                Button(L("Take back…")) { player.stop(); go(.revertComparison(c.id)) }
                Spacer()
                Menu {
                    Button(L("Record the “after” again")) { model.renderB(c.id) }.disabled(model.busy != nil)
                    Button(L("Save the “after” as…")) { save(c, b) }
                    Divider()
                    Button(L("Delete this comparison")) { player.stop(); model.deleteComparison(c.id); go(.home) }
                } label: { Image(systemName: "ellipsis.circle") }
                    .menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize().accessibilityLabel(L("More"))
            }
        } else {
            Text(c.status == .kept ? L("You kept it.") : c.status == .reverted ? L("Taken back.") : L("Partly taken back."))
                .font(.callout.weight(.semibold))
            Button(L("Delete this comparison")) { player.stop(); model.deleteComparison(c.id); go(.home) }.controlSize(.small)
        }
    }

    /** every B revision has its own path: a new render reloads the player, waveform and difference (#32) */
    func load(_ c: Comparison, _ b: String) {
        let key = "\(c.id)|\(b)|\(c.bRevision ?? 0)"
        guard uiLoadedFor.v != key else { return }
        uiLoadedFor.v = key
        player.load(a: c.aFile, b: b, metricsA: c.aMetrics, metricsB: c.bMetrics)
    }

    func save(_ c: Comparison, _ path: String) {
        let panel = NSSavePanel()
        panel.nameFieldStringValue = "\(c.projectName) \(c.from)-\(c.to) \(L("after")).wav"
        bringToFront()
        if panel.runModal() == .OK, let url = panel.url {
            try? FileManager.default.copyItem(at: URL(fileURLWithPath: path), to: url)
        }
    }
}

struct BackButton: View {
    let action: () -> Void
    var body: some View {
        Button(action: action) { Label(L("Back"), systemImage: "chevron.left") }
            .buttonStyle(.borderless).keyboardShortcut(.cancelAction)
    }
}

/** taking a change back: first in words what will happen, then only on confirmation */
struct RevertView: View {
    enum Target: Equatable { case changeSet(String), comparison(String) }
    @EnvironmentObject var model: AppModel
    let target: Target
    let go: (Route) -> Void
    @StateObject private var uiPlan = Box<[JSON]?>(nil)
    @StateObject private var uiResult = Box<[String]?>(nil)

    var ids: [String] {
        switch target {
        case let .changeSet(id): return [id]
        case let .comparison(id): return model.comparisons.first { $0.id == id }?.revertTargets ?? []
        }
    }
    var names: [String] {
        ids.compactMap { id in model.changeSets.first { $0["change_set"] as? String == id }?["name"] as? String }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            BackButton { go(.home) }
            Text(L("Take back “%@”?", names.isEmpty ? L("this change") : names.joined(separator: ", "))).font(.title3.bold()).lineLimit(3)
            if let result = uiResult.v {
                RevertLines(lines: result)
                Button(L("Done")) { go(.home) }.buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
            } else if let plan = uiPlan.v {
                planView(plan)
            } else {
                HStack { ProgressView().controlSize(.small); Text(L("Checking what can be taken back…")).font(.callout) }
            }
        }
        .task(id: ids) {
            if model.simulated { uiPlan.v = Snapshots.samplePlan; return }
            let plans = await model.revertPlan(ids)
            uiPlan.v = plans.flatMap { $0.1["plan"] as? [JSON] ?? [] }
        }
    }

    @ViewBuilder func planView(_ plan: [JSON]) -> some View {
        let will = plan.filter { ($0["status"] as? String) == "will do" }
        let conflicts = plan.filter { ($0["status"] as? String) == "conflict" }
        let lost = plan.filter { ($0["status"] as? String) == "unsupported" }
        if plan.isEmpty {
            Text(L("There is nothing left to take back.")).font(.callout)
            Button(L("Done")) { go(.home) }
        } else {
            VStack(alignment: .leading, spacing: 6) {
                ForEach(Array(will.enumerated()), id: \.offset) { _, i in PlanLine(symbol: "checkmark.circle", tint: .green, text: planWords(i)) }
                ForEach(Array(conflicts.enumerated()), id: \.offset) { _, i in
                    PlanLine(symbol: "hand.raised", tint: .orange, text: L("%@ stays as it is: it was changed again since (by you or someone else).", changeWords(i)))
                }
                ForEach(Array(lost.enumerated()), id: \.offset) { _, i in
                    PlanLine(symbol: "exclamationmark.triangle", tint: .orange, text: L("%@ cannot come back.", changeWords(i)))
                }
            }
            if !lost.isEmpty {
                Text(L("Settings of a replaced or removed plug-in are gone. To be safe, save a new version of the project in Cubase first (File › Save New Version)."))
                    .font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            } else {
                Text(L("Your own edits in Cubase stay."))
                    .font(.caption).foregroundStyle(.secondary)
            }
            HStack {
                Spacer()
                Button(L("Cancel")) { go(.home) }
                Button(L("Take back")) {
                    Task {
                        switch target {
                        case let .comparison(id): uiResult.v = await model.revertComparison(id)
                        case .changeSet: uiResult.v = await model.revert(ids).lines
                        }
                    }
                }
                .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
                .disabled(will.isEmpty || model.busy != nil)
            }
        }
    }

    func changeWords(_ item: JSON) -> String {
        let (title, v) = ChangeScope.parse(summary: item["change"] as? String ?? "")
        let short = title.replacingOccurrences(of: " …", with: "").trimmingCharacters(in: .whitespaces)
        return [short, v["track"] ?? v["name"]].compactMap { $0 }.joined(separator: " · ")
    }

    func planWords(_ item: JSON) -> String {
        let what = changeWords(item)
        let action = (item["action"] as? String ?? "").lowercased()
        let how: String
        if action.contains("restore") { how = L("back to the values before") }
        else if action.contains("delete the notes") { how = L("the notes it wrote are removed") }
        else if action.contains("delete the part") { how = L("the part it created is removed") }
        else if action.contains("delete the track") { how = L("the track it added is removed") }
        else if action.contains("automation") { how = L("the automation as it was before") }
        else if action.contains("undo") { how = L("undone in Cubase") }
        else { how = item["action"] as? String ?? "" }
        return how.isEmpty ? what : "\(what): \(how)"
    }
}

struct PlanLine: View {
    let symbol: String
    let tint: Color
    let text: String
    var body: some View {
        HStack(alignment: .top, spacing: 8) {
            Image(systemName: symbol).foregroundStyle(tint).accessibilityHidden(true)
            Text(text).font(.callout).fixedSize(horizontal: false, vertical: true)
        }
        .accessibilityElement(children: .combine)
    }
}

struct MetricsTable: View {
    let a: Metrics?
    let b: Metrics?
    func f(_ v: Double?, _ unit: String) -> String { v.map { String(format: "%.1f %@", $0, unit) } ?? "–" }
    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 2) {
            GridRow { Text(""); Text(L("Before")).bold(); Text(L("After")).bold() }
            GridRow { Text(L("Loudness")); Text(f(a?.lufs, "LUFS")); Text(f(b?.lufs, "LUFS")) }
            GridRow { Text(L("Peak")); Text(f(a?.truePeak, "dBTP")); Text(f(b?.truePeak, "dBTP")) }
            GridRow { Text(L("Dynamics")); Text(f(a?.lra, "LU")); Text(f(b?.lra, "LU")) }
            GridRow { Text(L("Stereo")); Text(a?.correlation.map { String(format: "%.2f", $0) } ?? "–"); Text(b?.correlation.map { String(format: "%.2f", $0) } ?? "–") }
        }
        .font(.caption)
        .accessibilityElement(children: .contain)
    }
}

struct Waveforms: View {
    @ObservedObject var player: ABPlayer
    var body: some View {
        VStack(spacing: 2) {
            wave(player.peaksA, label: L("Before"), active: player.side == .a)
            wave(player.peaksB, label: L("After"), active: player.side == .b)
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
        .accessibilityLabel(L("Waveforms of before and after"))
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
 *  menu keeps its size and the buttons stay reachable (#39) */
struct RevertLines: View {
    let lines: [String]
    static let shown = 6

    var conflicts: Int { lines.filter { $0.localizedCaseInsensitiveContains("conflict") }.count }

    var body: some View {
        if lines.count <= Self.shown {
            ForEach(lines, id: \.self) { Text($0).font(.caption).fixedSize(horizontal: false, vertical: true) }
        } else {
            VStack(alignment: .leading, spacing: 2) {
                Text(L("%d changes", lines.count) + (conflicts > 0 ? ", " + L("%d left as they are", conflicts) : "")).font(.caption.bold())
                ScrollView {
                    VStack(alignment: .leading, spacing: 2) {
                        ForEach(Array(lines.enumerated()), id: \.offset) { _, l in
                            Text(l).font(.caption).lineLimit(3).truncationMode(.middle).frame(maxWidth: .infinity, alignment: .leading)
                        }
                    }
                }
                .frame(height: 120)
                .accessibilityLabel(L("What was taken back, %d lines", lines.count))
            }
        }
    }
}
