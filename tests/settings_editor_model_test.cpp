// SPDX-License-Identifier: Apache-2.0
#include "settings_editor_model.h"
#include <stdexcept>
#include <iostream>

int main ()
{
    using namespace CubaseMcp::Editor;
    using nlohmann::json;
    auto check = [] (bool ok) { if (!ok) throw std::runtime_error ("editor state mismatch"); };
    for (auto code : {"en", "de", "fr", "es", "it", "pt", "ja", "zh", "ru", "unknown"}) {
        auto file = json {{"default", "assist"}};
        auto s = state (file, json::object (), json::array (), true, nullptr, code);
        check (s.valid && s.modeEnabled && s.mode == 1 && !s.paused && !s.warning && !s.notice.empty ());
        file["paused"] = true;
        s = state (file, json::object (), json::array (), true, nullptr, code);
        check (s.paused && s.status == translate (code, "Paused", "Pausiert"));
        file["paused"] = false;
        s = state (file, {{"allow", json::array ({"save"})}}, json::array (), true, nullptr, code);
        check (s.warning);
        s = state (file, {}, json::array (), true, "paused", code);
        check (!s.modeEnabled && s.mode == 3 && s.status == translate (code, "Paused", "Pausiert"));
        s = state (file, {}, json::array (), false, "observe", code);
        check (!s.modeEnabled && s.mode == 0 && s.status == translate (code, "Offline", "Offline"));
        s = state (file, {{"error", "broken"}}, json::array (), true, nullptr, code);
        check (!s.valid && !s.modeEnabled && s.mode == -1);
        s = state (nullptr, {}, json::array (), true, nullptr, code);
        check (!s.valid);
        s = state (json::object (), {}, json::array ({{{"name", "Cubase MCP Companion #1"}}, {{"name", "Codex desktop #2"}}}), true, nullptr, code);
        check (s.mode == 2 && s.client == translate (code, "Last active: ", "Zuletzt aktiv: ") + "Codex");
    }
    check (language ("ZH-Hans") == "zh" && language ("pt_BR") == "pt");
    check (translate (language ("nl-NL"), "Pause AI", "KI pausieren") == "Pause AI");
    check (translate (language (""), "Pause AI", "KI pausieren") == "Pause AI");
    check (translate ("ja", "Pause AI", "KI pausieren") == "AI を一時停止");
    std::cout << "Shared editor state and nine languages passed\n";
}
