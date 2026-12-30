// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Connection status for explicit setup and diagnostic checks.
import AppKit
import CompanionCore
import SwiftUI

/** what the header says: the state in one sentence and the one thing to do, if any */
struct StatusText {
    var title: String
    var sentence: String
    var symbol: String
    var tint: Color

    @MainActor init(model: AppModel) {
        let s = model.state
        if model.status["restart_required"] as? Bool == true {
            (title, sentence, symbol, tint) = (L("No connection"), L("Native fault. Restart Cubase before continuing."), "exclamationmark.triangle", .red)
            return
        }
        switch s {
        case .cubaseClosed:
            (title, sentence, symbol, tint) = (L("Cubase is not running"), L("Start Cubase, then your assistant can work with it."), "moon.zzz", .secondary)
        case .extensionInactive:
            (title, sentence, symbol, tint) = (L("No connection"),
                                               L("Check that MCP for Cubase is enabled and its local port is available. The extension retries every 10 seconds."), "puzzlepiece.extension", .orange)
        case let .connectionFailed(why):
            (title, sentence, symbol, tint) = (L("No connection"), L("MCP for Cubase answered with an error: %@. If it stays, restart Cubase.", why), "exclamationmark.triangle", .orange)
        case .noProject:
            (title, sentence, symbol, tint) = (L("No project open"), L("Open a project in Cubase, or create an empty one."), "doc.badge.plus", .secondary)
        case .ready:
            if model.effectiveAccess.mode == .paused {
                (title, sentence, symbol, tint) = (L("Paused"), L("No assistant can read or change anything right now."), "pause.circle", .orange)
            } else if let w = model.updateWaiting {
                (title, sentence, symbol, tint) = (L("Restart Cubase"), L("MCP for Cubase %@ is installed, Cubase still uses %@. After a restart the new version is active.", w.installed, w.loaded),
                                                   "arrow.clockwise.circle", .orange)
            } else if model.noAssistantConnected {
                (title, sentence, symbol, tint) = (L("Connect your assistant"), L("“%@” is open, but no assistant is connected yet.", model.projectName),
                                                   "person.badge.plus", .orange)
            } else {
                (title, sentence, symbol, tint) = (L("Ready"), (model.effectiveAccess.mode == .assist && model.access?.allowed.isEmpty == false
                    ? L("Extra permissions active. Some actions cannot be undone.") : accessSentence(model.effectiveAccess.mode)), "checkmark.circle", .green)
            }
        }
    }
}

func accessSentence(_ m: AccessMode) -> String {
    switch m {
    case .paused: return L("No assistant can read or change anything right now.")
    case .observe: return L("Assistants can listen, not change.")
    case .assist: return L("Editing with undo support.")
    case .full: return L("Assistants can change everything.")
    }
}
