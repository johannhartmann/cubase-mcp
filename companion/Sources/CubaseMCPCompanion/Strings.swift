// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
import Foundation

enum Lang {
    static let choices = [("en", "English"), ("de", "Deutsch"), ("fr", "Français"),
                          ("es", "Español"), ("it", "Italiano"), ("pt", "Português"),
                          ("ja", "日本語"), ("zh", "简体中文"), ("ru", "Русский")]
    static let preference = "interfaceLanguage"
    static var override: String? // snapshot fixtures only
    static let current: String = {
        let saved = UserDefaults.standard.string(forKey: preference) ?? ""
        if choices.contains(where: { $0.0 == saved }) { return saved }
        return Locale.preferredLanguages.first.map { String($0.prefix(2)).lowercased() } ?? "en"
    }()
    static var code: String { override ?? current }
    static var german: Bool { code == "de" }
    static let tables: [String: [String: String]] = {
        guard let url = Bundle.main.url(forResource: "ui-languages", withExtension: "json"),
              let data = try? Data(contentsOf: url),
              let tables = try? JSONDecoder().decode([String: [String: String]].self, from: data)
        else { return [:] }
        return tables
    }()
}

func L(_ english: String, _ args: CVarArg...) -> String {
    let format = (Lang.german ? germanStrings[english] : Lang.tables[Lang.code]?[english]) ?? english
    return args.isEmpty ? format : String(format: format, arguments: args)
}
