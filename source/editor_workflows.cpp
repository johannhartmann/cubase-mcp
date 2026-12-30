// SPDX-License-Identifier: Apache-2.0
#include "editor_workflows.h"
#include <algorithm>
#include <set>
#include <cstring>
#include <stdexcept>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace CubaseMcp::Editor {
namespace {
void label (Form& f, std::string text) { f.fields.push_back ({"", "label", std::move (text), nullptr}); }
void button (Form& f, std::string id, std::string text, bool enabled = true) { f.fields.push_back ({std::move (id), "button", std::move (text), nullptr, {}, enabled}); }
std::string timestamp (int offset = 0) {
    auto t = std::time (nullptr) + offset; std::tm tm {};
#ifdef _WIN32
    localtime_s (&tm, &t);
#else
    localtime_r (&t, &tm);
#endif
    std::ostringstream s; s << std::put_time (&tm, "%Y-%m-%dT%H:%M:%S"); return s.str ();
}
std::string value (const json& j, const char* key) { return j.value (key, std::string ()); }
}
void Workflows::guard (const std::string& id)
{
    auto current = services.call ("cubase_status", json::object ()).value ("project", json::object ());
    if (id.empty () || !current.value ("open", false) || value (current, "id") != id)
        throw std::runtime_error (tr ("The project changed. Check the open project.", "Projekt gewechselt. Prüfe das offene Projekt."));
}
bool Workflows::sameEdit (const json& a, const json& b)
{
    if (value (a, "project") != value (b, "project") || value (a, "change_set") != value (b, "change_set") ||
        value (a, "started") != value (b, "started") || value (a, "status") != "finished" || value (b, "status") != "finished") return false;
    auto sequences = [] (const json& j) { json out = json::array (); for (auto& r : j.value ("records", json::array ())) out.push_back (r.value ("seq", json ())); return out; };
    return sequences (a) == sequences (b);
}
void Workflows::checkEdit (const json& set)
{
    if (!sameEdit (set, services.call ("list_changes", {{"change_set", set.at ("change_set")}})))
        throw std::runtime_error (tr ("The edit changed. Refresh the change history.", "Die Änderung ist nicht mehr aktuell. Aktualisiere den Änderungsverlauf."));
}
json Workflows::ranking (const std::string& text, int count, int pick)
{
    json out = json::array ();
    std::set<int> used;
    for (unsigned char c : text) {
        if (!std::isalnum (c)) continue;
        int n = std::isdigit (c) ? c - '0' : std::toupper (c) - 'A' + 1;
        if (n < 1 || n > count || !used.insert (n).second || (out.empty () && n != pick)) throw std::runtime_error ("Invalid take ranking");
        out.push_back (n);
    }
    return out;
}
bool Workflows::pending (const json& a, const std::string& now)
{
    // Both timestamps use the existing ISO local-time format. Date arithmetic is supplied by the caller's cutoff.
    if (!a.is_object () || a.contains ("choice") || !a.contains ("order") || !a["order"].is_array () ||
        !a.contains ("takes") || !a["takes"].is_array () || (value (a, "created") < now || value (a, "created") > timestamp (60))) return false;
    std::set<int> indices;
    for (auto& i : a["order"]) {
        if (!i.is_number_integer ()) return false;
        int n = i.get<int> ();
        if (n < 0 || n >= int (a["takes"].size ()) || !indices.insert (n).second) return false;
    }
    return indices.size () >= 2 && indices.size () <= 26;
}
Form Workflows::show (const std::string& requested)
{
    player.reset ();
    page = requested;
    Form f;
    if (page == "permissions") {
        f.title = tr ("Permissions", "Berechtigungen");
        auto p = services.read ("access.json");
        label (f, tr ("Also allow in assist mode", "Mit Rückweg zusätzlich erlauben"));
        for (auto pair : {std::pair {"run_command", tr ("Run commands (save, record and discard separately)", "Befehle ausführen (Speichern, Aufnehmen und Verwerfen separat)")},
                          {"record", tr ("Start recording", "Aufnahme starten")}, {"save", tr ("Overwrite the project", "Projekt überschreiben")},
                          {"discard", tr ("Discard plug-in settings", "Plug-in-Einstellungen verwerfen")}}) {
            auto allow = p.value ("allow", json::array ());
            f.fields.push_back ({pair.first, "check", pair.second, std::find (allow.begin (), allow.end (), pair.first) != allow.end ()});
        }
        button (f, "allow", tr ("Save", "Speichern"));
        label (f, tr ("Individual assistants", "Einzelne Assistenten"));
        auto clients = p.value ("clients", json::object ());
        for (auto& [client, mode] : clients.items ()) {
            label (f, client + " · " + mode.get<std::string> ());
            button (f, "key:" + client, tr ("Copy key", "Schlüssel kopieren"));
            button (f, "remove-client:" + client, tr ("Remove", "Entfernen"));
        }
        f.fields.push_back ({"client", "input", tr ("Client name (for example claude-code)", "Clientname (z. B. claude-code)"), ""});
        f.fields.push_back ({"mode", "select", tr ("Default access", "Standardzugriff"), 0,
            {tr ("Read only", "Nur lesen"), tr ("Edit together", "Mitarbeiten"), tr ("Full access", "Vollzugriff"), tr ("Blocked", "Gesperrt")}});
        button (f, "client", tr ("Set mode", "Modus setzen"));
        label (f, tr ("A higher mode requires a client key in CUBASE_MCP_KEY.", "Für zusätzliche Rechte braucht der Client seinen Schlüssel in CUBASE_MCP_KEY."));
    } else if (page == "changes") {
        f.title = tr ("Latest changes", "Letzte Änderungen");
        auto status = services.call ("cubase_status", json::object ());
        project = value (status.value ("project", json::object ()), "id"); guard (project);
        changes = services.call ("list_changes", {{"limit", 100}}).value ("change_sets", json::array ());
        bool any = false;
        for (size_t i = 0; i < changes.size (); ++i) {
            auto& c = changes[i]; if (value (c, "project") != project) continue;
            any = true; label (f, value (c, "name") + " · " + value (c, "client") + " · " + value (c, "started"));
            if (value (c, "status") == "reverted") label (f, tr ("Taken back", "Zurückgenommen"));
            else button (f, "review:" + std::to_string (i), tr ("Take back…", "Zurücknehmen…"), value (c, "status") == "finished");
        }
        if (!any) label (f, tr ("No changes yet", "Noch keine Änderungen"));
    } else if (page == "references") {
        f.title = tr ("References", "Referenzen");
        auto status = services.call ("cubase_status", json::object ());
        auto p = status.value ("project", json::object ()); project = value (p, "id");
        label (f, tr ("Approve excerpts of a WAV or AIFF for this project only. Share the reference code with your assistant.", "Erlaube Ausschnitte einer WAV- oder AIFF-Datei nur für dieses Projekt. Teile den Referenzcode mit deinem Assistenten."));
        references = services.read ("references.json").value ("references", json::array ());
        for (size_t i = 0; i < references.size (); ++i) {
            auto& r = references[i]; label (f, value (r, "label") + " · " + value (r.value ("project", json::object ()), "name"));
            button (f, "reference-code:" + std::to_string (i), tr ("Copy code", "Code kopieren"));
            button (f, "revoke:" + std::to_string (i), tr ("Revoke", "Widerrufen"));
        }
        button (f, "pick-reference", tr ("Add a reference…", "Referenz hinzufügen…"), !project.empty ());
    } else if (page == "language") {
        f.title = tr ("Language", "Sprache");
        f.fields.push_back ({"language", "select", f.title, 0, {tr ("System language", "Systemsprache"), "English", "Deutsch", "Français", "Español", "Italiano", "Português", "日本語", "简体中文", "Русский"}});
        button (f, "language", tr ("Save", "Speichern"));
        label (f, tr ("Reopen the editor to change language.", "Zum Sprachwechsel den Editor erneut öffnen."));
    } else if (page == "auditions") {
        f.title = tr ("Blind comparison", "Blindvergleich");
        auditions = services.read ("auditions.json");
        for (size_t i = 0; i < auditions.size (); ++i) if (pending (auditions[i], timestamp (-12 * 3600)))
            button (f, "audition:" + std::to_string (i), value (auditions[i], "created") + " · " + std::to_string (auditions[i]["order"].size ()) + " Takes");
    } else throw std::runtime_error ("Unknown editor page");
    button (f, "page:" + page, tr ("Refresh", "Aktualisieren"));
    return f;
}
Form Workflows::action (const std::string& id, const json& fields)
{
    auto suffix = [&] (const char* prefix) { return id.substr (std::strlen (prefix)); };
    auto index = [&] (const char* prefix) { return std::stoul (suffix (prefix)); };
    if (id == "play" || id == "stop" || id == "seek" || id == "loop-in" || id == "loop-out" || id == "loop-full" || id == "playback") {
        if (!player) throw std::runtime_error ("No comparison open");
        double seconds = id == "seek" ? std::stod (value (fields, "seek")) : 0;
        player->command (id, fields.value ("take", 0), fields.value ("match", true), seconds);
        Form f; f.keep = true; return f;
    }
    if (id.rfind ("page:", 0) == 0) return show (suffix ("page:"));
    if (id == "allow") services.edit ("access.json", [&] (json& p) {
        json allow = p.value ("allow", json::array ());
        for (auto k : {"run_command", "record", "save", "discard"}) {
            allow.erase (std::remove (allow.begin (), allow.end (), k), allow.end ());
            if (fields.value (k, false)) allow.push_back (k);
        }
        p["allow"] = allow;
    });
    else if (id == "client") {
        auto client = value (fields, "client");
        client.erase (0, client.find_first_not_of (" \t\r\n"));
        client.erase (client.find_last_not_of (" \t\r\n") + 1);
        if (client.empty () || client.size () > 200) throw std::runtime_error ("Invalid client name");
        std::transform (client.begin (), client.end (), client.begin (), [] (unsigned char c) { return char (std::tolower (c)); });
        int mode = fields.value ("mode", -1); if (mode < 0 || mode > 3) throw std::runtime_error ("Invalid access mode");
        services.edit ("access.json", [&] (json& p) { p["clients"][client] = modes[mode]; if (!p["keys"].contains (client)) p["keys"][client] = services.token (); });
    } else if (id.rfind ("remove-client:", 0) == 0) services.edit ("access.json", [&] (json& p) {
        p["clients"].erase (suffix ("remove-client:")); if (p.contains ("keys")) p["keys"].erase (suffix ("remove-client:"));
    });
    else if (id.rfind ("key:", 0) == 0) {
        std::string key;
        services.edit ("access.json", [&] (json& p) {
            auto client = suffix ("key:"); if (!p.value ("clients", json::object ()).contains (client)) throw std::runtime_error ("Client no longer exists");
            auto& slot = p["keys"][client]; if (!slot.is_string () || slot.get<std::string> ().size () < 16) slot = services.token (); key = slot;
        });
        auto f = show (page); f.copy = key; return f;
    } else if (id.rfind ("review:", 0) == 0 || id == "review-again") {
        if (id != "review-again") target = changes.at (index ("review:"));
        guard (value (target, "project")); checkEdit (target);
        auto preview = services.call ("revert_changes", {{"change_set", target.at ("change_set")}, {"confirm", false}});
        if (preview.value ("change_set", json ()) != target.at ("change_set") || !preview.contains ("plan") || !preview["plan"].is_array ()) throw std::runtime_error ("Invalid recovery preview");
        Form f {tr ("What will change", "Was sich ändern wird")}; bool possible = false;
        for (auto& p : preview.value ("plan", json::array ())) {
            label (f, value (p, "change") + "\n" + value (p, "status") + " · " + value (p, "action") + "\n" + value (p, "why"));
            possible |= value (p, "status") == "will do";
        }
        button (f, "revert", tr ("Take back now", "Jetzt zurücknehmen"), possible);
        button (f, "page:changes", tr ("Cancel", "Abbrechen")); return f;
    } else if (id == "revert") {
        guard (value (target, "project")); checkEdit (target);
        auto result = services.call ("revert_changes", {{"change_set", target.at ("change_set")}, {"confirm", true}});
        if (result.value ("plan_changed", false)) return action ("review-again");
        if (!result.value ("complete", false)) {
            Form f {tr ("Some edits were kept.", "Einige Änderungen blieben erhalten.")};
            for (auto& p : result.value ("plan", json::array ())) label (f, value (p, "change") + " · " + value (p, "status"));
            button (f, "page:changes", tr ("Refresh", "Aktualisieren")); return f;
        }
    } else if (id.rfind ("reference-code:", 0) == 0) { auto ref = value (references.at (index ("reference-code:")), "id"); auto f = show (page); f.copy = ref; return f; }
    else if (id.rfind ("revoke:", 0) == 0) {
        auto ref = references.at (index ("revoke:"));
        services.edit ("references.json", [&] (json& j) { auto& rows = j["references"]; rows.erase (std::remove_if (rows.begin (), rows.end (), [&] (const json& r) { return r.value ("id", "") == ref.value ("id", ""); }), rows.end ()); });
    } else if (id == "reference") {
        guard (project); std::string path = value (fields, "path"); auto revision = services.revision (path);
        if (revision.empty ()) throw std::runtime_error ("Reference file unavailable");
        auto p = services.call ("cubase_status", json::object ()).at ("project"); guard (project);
        services.edit ("references.json", [&] (json& j) {
            if (!j.contains ("references")) j["references"] = json::array ();
            j["references"].push_back ({{"id", "ref_" + services.token ().substr (0, 16)}, {"path", path}, {"revision", revision}, {"label", value (fields, "label")}, {"project", p}, {"created", timestamp ()}}); j["version"] = 1;
        });
    } else if (id == "language") {
        const char* codes[] = {"", "en", "de", "fr", "es", "it", "pt", "ja", "zh", "ru"};
        int i = fields.value ("language", -1); if (i < 0 || i > 9) throw std::runtime_error ("Invalid language"); services.saveLanguage (codes[i]);
    } else if (id.rfind ("audition:", 0) == 0) {
        audition = auditions.at (index ("audition:"));
        if (!pending (audition, timestamp (-12 * 3600))) throw std::runtime_error ("Comparison expired");
        for (auto& n : audition.at ("order")) {
            auto& t = audition.at ("takes").at (n.get<size_t> ());
            if (services.revision (value (t, "file")) != value (t, "revision")) throw std::runtime_error (tr ("A take is missing or has changed. Prepare another comparison.", "Ein Take fehlt oder wurde geändert. Erstelle einen neuen Vergleich."));
        }
        std::vector<std::string> paths; std::vector<double> gains;
        for (auto& n : audition.at ("order")) { auto& t = audition.at ("takes").at (n.get<size_t> ()); paths.push_back (value (t, "file")); auto db = audition.value ("gain_db", json::array ()); gains.push_back (gains.size () < db.size () ? db[gains.size ()].get<double> () : 0.); }
        player = std::make_unique<Player> (paths, gains);
        Form f {tr ("Blind comparison", "Blindvergleich")};
        std::vector<std::string> letters; for (size_t i = 0; i < audition["order"].size (); ++i) letters.push_back (std::string (1, char ('A' + i)));
        f.fields.push_back ({"take", "select", f.title, 0, letters});
        f.fields.push_back ({"match", "check", tr ("Same loudness", "Gleiche Lautheit"), true});
        button (f, "play", tr ("Play", "Abspielen")); button (f, "stop", tr ("Pause", "Pause"));
        f.fields.push_back ({"seek", "input", tr ("Position (seconds)", "Position (Sekunden)"), "0"});
        button (f, "seek", tr ("Go", "Los"));
        button (f, "loop-in", tr ("Start", "Anfang")); button (f, "loop-out", tr ("End", "Ende"));
        button (f, "loop-full", tr ("Full loop", "Ganze Passage"));
        auto rankLabel = tr ("Optional ranking ({0}) and notes", "Optionale Reihenfolge ({0}) und Notizen");
        auto placeholder = rankLabel.find ("{0}"); if (placeholder != std::string::npos) rankLabel.replace (placeholder, 3, letters.size () == 2 ? "B A" : "B A C");
        f.fields.push_back ({"ranking", "input", rankLabel, ""});
        f.fields.push_back ({"notes", "input", tr ("Notes", "Notizen"), ""});
        button (f, "choose", tr ("Choose current take…", "Diesen Take wählen…")); return f;
    } else if (id == "choose") {
        player.reset ();
        int n = fields.value ("take", -1); auto& t = audition.at ("takes").at (audition.at ("order").at (n).get<size_t> ());
        if (services.revision (value (t, "file")) != value (t, "revision")) throw std::runtime_error ("Take changed since playback");
        auto ranks = ranking (value (fields, "ranking"), int (audition.at ("order").size ()), n + 1);
        std::string id = value (audition, "id"); if (id.find_first_not_of ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) throw std::runtime_error ("Invalid audition id");
        services.edit ("audition-choices/" + id + ".json", [&] (json& j) {
            if (!j.empty ()) throw std::runtime_error (tr ("Waiting for Cubase to confirm.", "Warte auf Bestätigung von Cubase."));
            j = {{"audition", id}, {"take", n + 1}, {"revision", t.at ("revision")}, {"ranking", ranks}, {"notes", value (fields, "notes")}, {"by", "editor"}, {"at", timestamp ()}};
        });
        auto result = services.call ("audition_takes", {{"action", "status"}, {"audition", id}});
        auto updated = services.read ("auditions.json");
        auto confirmed = std::find_if (updated.begin (), updated.end (), [&] (const json& a) { return value (a, "id") == id; });
        if (confirmed == updated.end () || value (confirmed->value ("choice", json::object ()), "revision") != value (t, "revision"))
            throw std::runtime_error (tr ("Choice not confirmed.", "Auswahl nicht bestätigt."));
        Form f {tr ("Blind comparison", "Blindvergleich")};
        label (f, tr ("Pick  ", "Auswahl  ") + std::string (1, char ('A' + n)));
        for (size_t i = 0; i < audition["order"].size (); ++i) label (f, std::string (1, char ('A' + i)) + " · " + value (audition["takes"][audition["order"][i].get<size_t> ()], "label")); button (f, "page:auditions", tr ("Done", "Fertig")); return f;
    } else throw std::runtime_error ("Unknown editor action");
    return show (page);
}
} // namespace CubaseMcp::Editor
