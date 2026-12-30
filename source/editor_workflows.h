// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "settings_editor_model.h"
#include "editor_player.h"
#include <functional>
#include <memory>
#include <mutex>

namespace CubaseMcp::Editor {
using json = nlohmann::json;

// Native views render these controls. Business rules and labels are shared, not duplicated in AppKit/Win32.
struct Field {
    std::string id, kind, label;
    json value;
    std::vector<std::string> options;
    bool enabled = true;
};
struct Form { std::string title; std::vector<Field> fields; std::string copy; bool keep = false; };
struct Services {
    std::function<json (const std::string&, const json&)> call;
    std::function<json (const std::string&)> read;
    std::function<void (const std::string&, const std::function<void (json&)>&)> edit;
    std::function<std::string (const std::string&)> revision;
    std::function<std::string ()> token;
    std::function<void (const std::string&)> saveLanguage;
};
class Workflows {
    Services services;
    std::string code, page, project;
    json changes = json::array (), references = json::array (), auditions = json::array ();
    json target, audition;
    std::unique_ptr<Player> player;
    std::string tr (const char* en, const char* de) const { return translate (code, en, de); }
    void guard (const std::string& id);
    void checkEdit (const json& set);
public:
    Workflows (Services services, std::string language) : services (std::move (services)), code (std::move (language)) {}
    Form show (const std::string& page);
    Form action (const std::string& action, const json& fields = json::object ());
    static bool sameEdit (const json& a, const json& b);
    static json ranking (const std::string& text, int count, int pick);
    static bool pending (const json& audition, const std::string& now);
    json currentAudition () const { return audition; }
};

// One result slot per view: no native window pointer crosses a worker boundary.
struct WorkflowResult {
    std::mutex mutex;
    bool busy = false, ready = false, closed = false;
    Form form;
};
std::shared_ptr<Workflows> makeWorkflows (const std::string& language);
void submit (const std::shared_ptr<WorkflowResult>& result, const std::shared_ptr<Workflows>& model,
             const std::string& action, const json& fields = json::object ());
} // namespace CubaseMcp::Editor
