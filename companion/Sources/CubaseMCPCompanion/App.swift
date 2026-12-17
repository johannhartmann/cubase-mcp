// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The menu bar companion of Cubase MCP: optional. Quitting it changes nothing for MCP clients; they talk to the
// extension in Cubase directly.
import AppKit
import CompanionCore
import SwiftUI

@main
struct CompanionApp: App {
    @StateObject private var model = AppModel()

    init() {
        // "Cubase MCP" --snapshot DIR: renders every page in simulated states to PNGs and quits (UI tests)
        let args = CommandLine.arguments
        if let i = args.firstIndex(of: "--snapshot"), i + 1 < args.count {
            Snapshots.render(to: URL(fileURLWithPath: args[i + 1]))
            exit(0)
        }
    }

    var body: some Scene {
        MenuBarExtra {
            MainView().environmentObject(model)
        } label: {
            // the state is in the symbol's shape and in its accessibility label, never in color alone
            Image(systemName: model.state.symbol)
                .accessibilityLabel("Cubase MCP: \(model.state.title)")
        }
        .menuBarExtraStyle(.window)
    }
}

enum Page: String, CaseIterable, Identifiable {
    case overview = "Overview", setup = "Setup", activity = "Activity", listen = "Listen", auditions = "Auditions", access = "Access", connect = "Connect", updates = "Updates"
    var id: String { rawValue }
    var symbol: String {
        switch self {
        case .overview: return "gauge.with.dots.needle.33percent"
        case .setup: return "list.number"
        case .activity: return "clock.arrow.circlepath"
        case .listen: return "headphones"
        case .auditions: return "rectangle.stack"
        case .access: return "lock.shield"
        case .connect: return "link"
        case .updates: return "arrow.down.circle"
        }
    }
}

struct MainView: View {
    @EnvironmentObject var model: AppModel
    @AppStorage("page") private var storedPage: Page = .overview
    var fixedPage: Page? = nil // snapshots
    private var page: Page {
        get { fixedPage ?? storedPage }
        nonmutating set { storedPage = newValue }
    }
    @AppStorage("sawSetup") private var sawSetup = false

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            StatusHeader()
            Picker("Page", selection: Binding(get: { page }, set: { page = $0 })) {
                ForEach(Page.allCases) { p in
                    // a segmented control reads its images' descriptions (not .accessibilityLabel): the page name, not
                    // the symbol's ("audiobook") (#39)
                    Image(nsImage: NSImage(systemSymbolName: p.symbol, accessibilityDescription: p.rawValue) ?? NSImage())
                        .help(p.rawValue).tag(p).accessibilityLabel(p.rawValue)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            Text(page.rawValue).font(.headline)
            Group {
                switch page {
                case .overview: OverviewPage()
                case .setup: SetupPage()
                case .activity: ActivityPage()
                case .listen: ListenPage()
                case .auditions: AuditionsPage()
                case .access: AccessPage()
                case .connect: ConnectPage()
                case .updates: UpdatesPage()
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            if let busy = model.busy {
                HStack { ProgressView().controlSize(.small); Text(busy).font(.callout) }
                    .accessibilityElement(children: .combine)
            }
            if let m = model.message {
                HStack(alignment: .top) {
                    Text(m).font(.callout).textSelection(.enabled).fixedSize(horizontal: false, vertical: true)
                    Spacer()
                    Button { model.message = nil } label: { Image(systemName: "xmark") }.buttonStyle(.borderless).accessibilityLabel("Dismiss message")
                }
                .padding(8)
                .background(.quaternary, in: RoundedRectangle(cornerRadius: 6))
            }
            Divider()
            HStack {
                Button("Reconnect") { model.reconnect() }.keyboardShortcut("r")
                Spacer()
                Button("Quit companion") { NSApp.terminate(nil) }.keyboardShortcut("q")
                    .help("Assistants stay connected: they talk to Cubase directly.")
            }
        }
        .padding(14)
        .frame(width: 460)
        .onAppear {
            // first launch: show the walkthrough until the extension answered once
            if !sawSetup && model.state != .ready { page = .setup }
            if model.state == .ready { sawSetup = true }
        }
    }
}

struct StatusHeader: View {
    @EnvironmentObject var model: AppModel

    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Image(systemName: model.state.symbol)
                .font(.title2)
                .foregroundStyle(model.state.isReady ? Color.green : (model.state == .cubaseClosed ? Color.secondary : Color.orange))
                .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 2) {
                Text(model.state.title).font(.title3.bold())
                Text(model.state.advice(access: model.effectiveAccess)).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
        }
        .accessibilityElement(children: .combine)
    }
}
