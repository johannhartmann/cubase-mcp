// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "editor_languages.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <string>

namespace CubaseMcp::Editor {
inline constexpr const char* modes[] = {"observe", "assist", "full", "paused"};

inline std::string language (std::string code)
{
    code = code.substr (0, code.find_first_of ("-_"));
    std::transform (code.begin (), code.end (), code.begin (), [] (unsigned char c) { return char (std::tolower (c)); });
    return code;
}

inline std::string translate (const std::string& code, const char* en, const char* de)
{
    if (code == "de") return de;
    for (const auto& word : translations)
        if (code == word.language && en == std::string (word.english)) return word.text;
    return en;
}

struct State {
    bool valid = false, paused = false, modeEnabled = false, warning = false;
    int mode = -1;
    std::string status, client, notice;
};

// Both native views render this state. No project traversal, host calls or settings writes.
inline State state (const nlohmann::json& file, const nlohmann::json& permissions,
                    const nlohmann::json& clients, bool online, const char* overrideMode,
                    const std::string& code)
{
    auto tr = [&] (const char* en, const char* de) { return translate (code, en, de); };
    State s;
    s.status = online ? tr ("Ready", "Bereit") : tr ("Offline", "Offline");
    s.client = tr ("No recent activity", "Keine aktuelle Aktivität");
    for (const auto& item : clients) {
        auto name = item.value ("name", "");
        auto lower = language (name);
        if (lower.rfind ("cubase mcp companion", 0) == 0) continue;
        auto display = lower.rfind ("codex", 0) == 0 ? "Codex" :
            lower.rfind ("claude", 0) == 0 ? "Claude" : name.substr (0, name.find (" #"));
        s.client = tr ("Last active: ", "Zuletzt aktiv: ") + display;
        break;
    }
    s.valid = file.is_object () && !permissions.contains ("error");
    s.modeEnabled = s.valid && !overrideMode;
    if (!s.valid) {
        s.notice = tr ("Check permissions in the companion.", "Prüfe die Rechte in der Begleit-App.");
        return s;
    }
    s.paused = file.value ("paused", false);
    auto current = overrideMode ? std::string (overrideMode) : file.value ("default", "full");
    for (int i = 0; i < 4; ++i) if (current == modes[i]) s.mode = i;
    if (s.paused || current == "paused") {
        if (online) s.status = tr ("Paused", "Pausiert");
        s.notice = tr ("Paused for all projects. Diagnostics stay available.", "Alle Projekte pausiert. Diagnose bleibt verfügbar.");
    } else if (s.mode == 2 || (s.mode == 1 && permissions.contains ("allow"))) {
        s.warning = true;
        s.notice = tr ("Some actions cannot be undone.", "Einige Aktionen sind endgültig.");
    } else if (s.mode == 0) s.notice = tr ("Read and listen without editing.", "Lesen und anhören, ohne Änderungen.");
    else if (s.mode == 1) s.notice = tr ("Edit notes, mix and arrangement.", "Noten, Mix und Arrangement bearbeiten.");
    else s.notice = tr ("Check individual permissions.", "Einzelrechte prüfen.");
    return s;
}
} // namespace CubaseMcp::Editor
