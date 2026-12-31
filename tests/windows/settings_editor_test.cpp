// SPDX-License-Identifier: Apache-2.0
// Exercise the actual VST3 DLL with a disposable HWND host and isolated LOCALAPPDATA.
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/base/keycodes.h"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <nlohmann/json.hpp>

using namespace Steinberg;
using nlohmann::json;
namespace fs = std::filesystem;
static void check (bool ok, const char* message) { if (!ok) throw std::runtime_error (message); }
static std::wstring text (HWND h) { wchar_t value[1024] {}; GetWindowTextW (h, value, 1024); return value; }
static void save (const fs::path& path, const json& data) { std::ofstream (path) << data.dump (); }
static json read (const fs::path& path) { std::ifstream in (path); return json::parse (in); }

int wmain (int argc, wchar_t** argv)
{
    try {
        check (argc == 2, "plugin path required");
        auto root = fs::temp_directory_path () / (L"cubase-editor-test-" + std::to_wstring (GetCurrentProcessId ()));
        check (!fs::exists (root), "test directory already exists");
        fs::create_directories (root / "cubase-mcp");
        _wputenv_s (L"LOCALAPPDATA", root.c_str ());
        _wputenv_s (L"CUBASE_MCP_ACCESS", L"");
        auto policy = root / "cubase-mcp/access.json";
        HMODULE dll = LoadLibraryW (argv[1]); check (dll, "LoadLibrary");
        auto init = reinterpret_cast<bool (*) ()> (GetProcAddress (dll, "InitDll"));
        auto exitDll = reinterpret_cast<bool (*) ()> (GetProcAddress (dll, "ExitDll"));
        auto getFactory = reinterpret_cast<IPluginFactory* (PLUGIN_API*) ()> (GetProcAddress (dll, "GetPluginFactory"));
        check (init && exitDll && getFactory && init (), "DLL entry points");
        auto factory = getFactory (); check (factory && factory->countClasses () == 2, "factory");
        HWND host = CreateWindowExW (0, L"STATIC", L"Editor test host", WS_OVERLAPPEDWINDOW,
                                    0, 0, 900, 900, nullptr, nullptr, nullptr, nullptr);
        check (host, "test host");
        // Focus is defined only for an available window; hidden hosts differ between desktop and CI sessions.
        ShowWindow (host, SW_SHOWNOACTIVATE);
        for (int kind = 0; kind < 2; ++kind) {
            PClassInfo info {}; check (factory->getClassInfo (kind, &info) == kResultOk, "class info");
            Vst::IEditController* controller = nullptr;
            check (factory->createInstance (info.cid, INLINE_UID_OF (Vst::IEditController), (void**)&controller) == kResultOk, "controller");
            check (!controller->createView (nullptr) && !controller->createView ("unknown"), "unsupported view");
            if (kind == 1) { check (!controller->createView (Vst::ViewType::kEditor), "insert has no editor"); controller->release (); continue; }
            const wchar_t* expected = L"Pause AI";
            switch (PRIMARYLANGID (GetUserDefaultUILanguage ())) {
                case LANG_GERMAN: expected = L"KI pausieren"; break;
                case LANG_FRENCH: expected = L"Pause IA"; break;
                case LANG_SPANISH: case LANG_PORTUGUESE: expected = L"Pausar IA"; break;
                case LANG_ITALIAN: expected = L"Pausa IA"; break;
                case LANG_JAPANESE: expected = L"AI を一時停止"; break;
                case LANG_CHINESE: expected = L"暂停 AI"; break;
                case LANG_RUSSIAN: expected = L"Пауза ИИ"; break;
            }
            // An old companion preference must never override the Windows UI language.
            for (auto language : {"en", "de"}) {
                std::ofstream (root / "cubase-mcp/language.txt") << language;
                save (policy, {{"default", "assist"}, {"custom", 42}, {"keys", {{"example", "test-marker-preserved"}}}});
                auto view = controller->createView (Vst::ViewType::kEditor); check (view, "project editor");
                auto second = controller->createView (Vst::ViewType::kEditor); check (second && second != view, "independent view"); second->release ();
                check (view->isPlatformTypeSupported (kPlatformTypeHWND) == kResultTrue && view->isPlatformTypeSupported ("NSView") == kResultFalse, "platform");
                check (view->attached (nullptr, kPlatformTypeHWND) != kResultTrue && view->attached (host, "NSView") != kResultTrue, "invalid attachment");
                check (view->checkSizeConstraint (nullptr) != kResultTrue && view->onSize (nullptr) != kResultTrue, "null size");
                IPlugViewContentScaleSupport* scaling = nullptr;
                check (view->queryInterface (INLINE_UID_OF (IPlugViewContentScaleSupport), (void**)&scaling) == kResultOk, "scaling interface");
                check (scaling->setContentScaleFactor (0) != kResultTrue, "invalid scale");
                for (float scale : {1.f, 1.5f, 2.f}) {
                    check (scaling->setContentScaleFactor (scale) == kResultTrue, "scale");
                    ViewRect minimum (0, 0, 1, 1); check (view->checkSizeConstraint (&minimum) == kResultTrue, "constraint");
                    check (minimum.getWidth () == int (188 * scale) && minimum.getHeight () == int (400 * scale), "scaled minimum");
                    check (view->attached (host, kPlatformTypeHWND) == kResultTrue, "attach");
                    check (view->attached (host, kPlatformTypeHWND) != kResultTrue, "double attach");
                    HWND panel = FindWindowExW (host, nullptr, L"CubaseMCPSettingsEditor", nullptr); check (panel, "child panel");
                    check (text (GetDlgItem (panel, 103)) == expected, "translated pause");
                    for (int width : {188, 197, 288, 416}) {
                        ViewRect size (0, 0, int (width * scale), int (400 * scale));
                        check (view->onSize (&size) == kResultTrue, "resize");
                        RECT area {}; GetClientRect (panel, &area);
                        for (int id = 100; id <= 113; ++id) {
                            HWND control = GetDlgItem (panel, id); check (control, "control exists");
                            RECT r {}; GetWindowRect (control, &r); MapWindowPoints (nullptr, panel, reinterpret_cast<POINT*> (&r), 2);
                            check (r.left >= 0 && r.right <= area.right, "horizontal clipping");
                        }
                    }
                    SetFocus (GetDlgItem (panel, 103));
                    check (GetFocus () == GetDlgItem (panel, 103), "test host can focus Pause");
                    BYTE keyboard[256] {}; GetKeyboardState (keyboard);
                    keyboard[VK_SHIFT] = keyboard[VK_LSHIFT] = keyboard[VK_RSHIFT] = 0;
                    SetKeyboardState (keyboard);
                    SendMessageW (GetDlgItem (panel, 103), WM_KEYDOWN, VK_TAB, 0);
                    if (GetFocus () != GetDlgItem (panel, 105))
                        std::cerr << "legacy preference=" << language << " scale=" << scale << " focused=" << GetDlgCtrlID (GetFocus ()) << " mode_enabled=" << IsWindowEnabled (GetDlgItem (panel, 105)) << '\n';
                    check (GetFocus () == GetDlgItem (panel, 105), "Tab to access mode");
                    check (view->onKeyDown (0, KEY_TAB, kShiftKey) == kResultTrue && GetFocus () == GetDlgItem (panel, 103), "host Shift-Tab");
                    HWND pause = GetDlgItem (panel, 103), mode = GetDlgItem (panel, 105);
                    auto press = [&] (int16 code) { bool taken = view->onKeyDown (0, code, 0) == kResultTrue; view->onKeyUp (0, code, 0); return taken; };
                    // After Tab the keys operate the focused control instead of reaching Cubase's key commands.
                    check (press (KEY_SPACE) && read (policy).value ("paused", false), "Space pauses");
                    check (view->onKeyDown (0, KEY_SPACE, 0) == kResultTrue && view->onKeyDown (0, KEY_SPACE, 0) == kResultTrue && !read (policy).value ("paused", true), "held Space toggles once");
                    view->onKeyUp (0, KEY_SPACE, 0);
                    check (view->onKeyDown ('s', 0, kCommandKey) == kResultFalse && view->onKeyDown (0, KEY_SPACE, kCommandKey) == kResultFalse, "Cubase keeps its key commands");
                    check (view->onKeyDown (0, KEY_TAB, 0) == kResultTrue && GetFocus () == mode, "Tab to list");
                    check (press (KEY_DOWN) && SendMessageW (mode, CB_GETDROPPEDSTATE, 0, 0), "arrow opens list");
                    check (press (KEY_DOWN) && SendMessageW (mode, CB_GETCURSEL, 0, 0) == 2 && read (policy)["default"] == "assist", "browsing does not grant access");
                    check (press (KEY_ESCAPE) && !SendMessageW (mode, CB_GETDROPPEDSTATE, 0, 0) && SendMessageW (mode, CB_GETCURSEL, 0, 0) == 1 && read (policy)["default"] == "assist", "Escape keeps access");
                    check (press (KEY_DOWN) && press (KEY_UP) && press (KEY_RETURN) && read (policy)["default"] == "observe", "Enter saves access");
                    // After a mouse click Space belongs to Cubase again.
                    SendMessageW (pause, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM (2, 2)); ReleaseCapture ();
                    check (GetFocus () == pause && !press (KEY_SPACE) && !read (policy).value ("paused", true), "Space plays after a click");
                    // Locked policy must not be overwritten; later retries preserve unknown keys.
                    HANDLE lock = CreateFileW ((policy.wstring () + L".lock").c_str (), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
                    check (lock != INVALID_HANDLE_VALUE, "lock");
                    SendMessageW (GetDlgItem (panel, 103), BM_CLICK, 0, 0);
                    check (!read (policy).value ("paused", false) && !text (GetDlgItem (panel, 113)).empty (), "locked save rejected");
                    CloseHandle (lock);
                    SendMessageW (GetDlgItem (panel, 103), BM_CLICK, 0, 0);
                    check (read (policy).value ("paused", false), "pause saved");
                    SendMessageW (GetDlgItem (panel, 103), BM_CLICK, 0, 0);
                    SendMessageW (GetDlgItem (panel, 105), CB_SETCURSEL, 0, 0);
                    SendMessageW (panel, WM_COMMAND, MAKEWPARAM (105, CBN_SELCHANGE), LPARAM (GetDlgItem (panel, 105)));
                    auto edited = read (policy);
                    check (!edited.value ("paused", true) && edited["default"] == "observe" && edited["custom"] == 42 && edited["keys"]["example"] == "test-marker-preserved", "saved policy preserved");
                    std::ofstream (policy) << "broken";
                    SendMessageW (panel, WM_TIMER, 1, 0);
                    check (!IsWindowEnabled (GetDlgItem (panel, 103)) && !IsWindowEnabled (GetDlgItem (panel, 105)), "broken policy disables editing");
                    save (policy, {{"default", "assist"}, {"custom", 42}, {"keys", {{"example", "test-marker-preserved"}}}});
                    // One failed read of a valid file must not lock the editor until the next edit.
                    HANDLE busy = CreateFileW (policy.c_str (), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                    check (busy != INVALID_HANDLE_VALUE, "exclusive policy");
                    SendMessageW (panel, WM_TIMER, 1, 0);
                    check (!IsWindowEnabled (pause), "unreadable policy disables editing");
                    CloseHandle (busy);
                    SendMessageW (panel, WM_TIMER, 1, 0);
                    check (IsWindowEnabled (pause) && IsWindowEnabled (mode), "readable policy enables editing again");
                    check (view->removed () == kResultTrue && !IsWindow (panel), "remove");
                    check (view->removed () == kResultTrue, "repeated remove");
                }
                scaling->release (); view->release ();
            }
            // Host destruction before removed must be safe too.
            auto view = controller->createView (Vst::ViewType::kEditor);
            check (view->attached (host, kPlatformTypeHWND) == kResultTrue, "last attach");
            DestroyWindow (host); view->removed (); view->release (); controller->release ();
        }
        factory->release (); check (exitDll (), "ExitDll"); FreeLibrary (dll);
        fs::remove_all (root);
        std::cout << "Native editor: system language, three scales, four widths, policy lock and lifecycle passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what () << '\n'; return 1; }
}
