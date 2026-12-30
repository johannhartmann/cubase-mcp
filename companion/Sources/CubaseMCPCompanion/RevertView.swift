// SPDX-License-Identifier: Apache-2.0
import CompanionCore
import SwiftUI

struct BackButton: View {
    let action: () -> Void
    var body: some View {
        Button(action: action) { Label(L("Back"), systemImage: "chevron.left") }
            .buttonStyle(.borderless).keyboardShortcut(.cancelAction)
    }
}

/** taking a change back: first in words what will happen, then only on confirmation */
struct RevertView: View {
    @EnvironmentObject var model: AppModel
    let id: String
    let go: (Route) -> Void
    @StateObject private var previewError = Box<String?>(nil)
    @StateObject private var uiPlan = Box<[JSON]?>(nil)
    @StateObject private var uiResult = Box<[String]?>(nil)

    var ids: [String] { [id] }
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
            } else if let error = previewError.v {
                Text(L("Could not check this change. Nothing was taken back.")).bold()
                Text(error).font(.callout).textSelection(.enabled)
            } else if let plan = uiPlan.v {
                planView(plan)
            } else {
                HStack { ProgressView().controlSize(.small); Text(L("Checking what can be taken back…")).font(.callout) }
            }
        }
        .task(id: ids) {
            if model.simulated { uiPlan.v = Snapshots.samplePlan; return }
            previewError.v = nil
            uiPlan.v = nil
            uiResult.v = nil
            do {
                let plan = try await model.mcp.revertPreview(id)
                if !Task.isCancelled { uiPlan.v = plan }
            } catch {
                if !Task.isCancelled { previewError.v = String(describing: error) }
            }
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
                if !will.isEmpty { Text(L("Will be undone")).font(.headline) }
                ForEach(Array(will.enumerated()), id: \.offset) { _, i in PlanLine(symbol: "checkmark.circle", tint: .green, text: planWords(i)) }
                if !conflicts.isEmpty || !lost.isEmpty {
                    Divider().padding(.vertical, 5)
                    Text(L("Cannot be undone")).font(.headline)
                }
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
                    Task { uiResult.v = await model.revert(ids).lines }
                }
                .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
                .disabled(will.isEmpty || model.busy != nil)
            }
        }
    }

    func changeWords(_ item: JSON) -> String {
        item["change"] as? String ?? ""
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
