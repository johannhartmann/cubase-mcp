// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// The app speaks the system's language where it has the words: German or English. The English text is the key;
// German comes from Strings_de.swift. Words not translated stay English.
import Foundation

enum Lang {
    /** set by the snapshots; otherwise the first preferred language decides */
    static var override: String?
    static var german: Bool {
        (override ?? Locale.preferredLanguages.first ?? "en").lowercased().hasPrefix("de")
    }
}

/** the text in the user's language, with %@ and %d filled in */
func L(_ english: String, _ args: CVarArg...) -> String {
    let format = Lang.german ? (germanStrings[english] ?? english) : english
    return args.isEmpty ? format : String(format: format, arguments: args)
}
