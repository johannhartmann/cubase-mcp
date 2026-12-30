// SPDX-License-Identifier: Apache-2.0
#include "editor_workflows.h"
#include "mcp_server.h"
#include "tool_audio.h"
#include "tool_access.h"
#include "atomic_file.h"
#include <fstream>
#ifdef _WIN32
#include "windows_files.h"
#include <bcrypt.h>
#else
#include <sys/file.h>
#include <unistd.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace CubaseMcp::Editor {
namespace {
thread_local Tools::CallContext* context = nullptr;
std::filesystem::path home () {
#ifdef _WIN32
    return windowsData ();
#else
    auto h = getenv ("HOME"); if (!h || !*h) throw std::runtime_error ("HOME unavailable");
    return std::filesystem::path (h) / "Library/Application Support/cubase-mcp";
#endif
}
json read (const std::string& name) {
    auto file = home () / std::filesystem::u8path (name);
    if (!std::filesystem::exists (file)) return name == "auditions.json" ? json::array () : json::object ();
    std::ifstream in (file); if (!in) throw std::runtime_error ("Cannot read " + name);
    auto result = json::parse (in);
    if (name == "auditions.json" ? !result.is_array () : !result.is_object ()) throw std::runtime_error ("Invalid " + name);
    return result;
}
void edit (const std::string& name, const std::function<void (json&)>& change) {
    auto file = home () / std::filesystem::u8path (name);
    std::filesystem::create_directories (file.parent_path ());
#ifdef _WIN32
    WinFiles::Handle lock (CreateFileW ((file.wstring () + L".lock").c_str (), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info {};
    if (!lock || !WinFiles::regular (lock.value, info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) throw std::runtime_error ("Settings are busy");
#else
    int fd = open ((file.string () + ".lock").c_str (), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw std::runtime_error ("Cannot lock settings");
    struct Close { int fd; ~Close () { close (fd); } } closeLock {fd};
    if (flock (fd, LOCK_EX | LOCK_NB)) throw std::runtime_error ("Settings are busy");
#endif
    auto data = read (name);
    if (name == "access.json" && Tools::accessJson ().contains ("error")) throw std::runtime_error ("Access policy is invalid");
    change (data); writeAtomic (file, data.dump (2));
}
std::string token () {
    unsigned char bytes[32];
#ifdef _WIN32
    if (BCryptGenRandom (nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) throw std::runtime_error ("Random generator unavailable");
#else
    arc4random_buf (bytes, sizeof bytes);
#endif
    const char* hex = "0123456789abcdef"; std::string out;
    for (auto b : bytes) { out += hex[b >> 4]; out += hex[b & 15]; } return out;
}
}
std::shared_ptr<Workflows> makeWorkflows (const std::string& language)
{
    Services services;
    services.read = read; services.edit = edit; services.token = token; services.revision = Tools::fileRevision;
    services.call = [] (const std::string& name, const json& args) {
        if (context && context->cancelled) throw std::runtime_error ("Cancelled");
        Tools::setClient ("cubase mcp editor");
        auto policy = read ("access.json");
        Tools::setClientKey (policy.value ("keys", json::object ()).value ("cubase mcp editor", ""));
        auto result = Tools::call (name, args, context);
        if (!result.known || result.isError) throw std::runtime_error (result.text);
        return result.structured;
    };
    services.saveLanguage = [] (const std::string& code) {
#ifdef _WIN32
        std::filesystem::create_directories (home ()); writeAtomic (home () / "language.txt", code);
#else
        auto value = CFStringCreateWithCString (nullptr, code.c_str (), kCFStringEncodingUTF8);
        CFPreferencesSetAppValue (CFSTR("interfaceLanguage"), value, CFSTR("io.github.johannhartmann.cubase-mcp.companion"));
        CFRelease (value);
        if (!CFPreferencesAppSynchronize (CFSTR("io.github.johannhartmann.cubase-mcp.companion"))) throw std::runtime_error ("Could not save language");
#endif
    };
    return std::make_shared<Workflows> (std::move (services), language);
}
void submit (const std::shared_ptr<WorkflowResult>& result, const std::shared_ptr<Workflows>& model,
             const std::string& action, const json& fields)
{
    std::lock_guard<std::mutex> guard (result->mutex);
    if (result->busy || result->closed) return;
    result->busy = true;
    if (!mcpEditorJob ([result, model, action, fields] (Tools::CallContext& ctx) {
        Form form;
        context = &ctx;
        try {
            { std::lock_guard<std::mutex> guard (result->mutex); if (result->closed) { result->busy = false; context = nullptr; return; } }
            form = model->action (action, fields);
        } catch (const std::exception& e) { form.title = e.what (); }
        context = nullptr;
        std::lock_guard<std::mutex> guard (result->mutex);
        result->form = std::move (form); result->ready = true; result->busy = false;
    })) {
        result->busy = false; result->ready = true; result->form = Form {"MCP for Cubase is not running"};
    }
}
} // namespace CubaseMcp::Editor
