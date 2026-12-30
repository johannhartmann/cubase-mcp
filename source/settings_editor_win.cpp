// SPDX-License-Identifier: Apache-2.0
// Project editor through the public VST3 HWND contract. All calls run on the host UI thread.
#include "public.sdk/source/common/pluginview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/base/keycodes.h"
#include "editor_workflows.h"
#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <uxtheme.h>
#include "windows_files.h"
#include "mcp_server.h"
#include "tool_access.h"
#include "tools.h"
#include <shellapi.h>
#include <fstream>
#include <cmath>

namespace CubaseMcp {
namespace {
std::wstring wide (const std::string& text)
{
    int n = MultiByteToWideChar (CP_UTF8, 0, text.data (), int (text.size ()), nullptr, 0);
    std::wstring out (n, 0);
    MultiByteToWideChar (CP_UTF8, 0, text.data (), int (text.size ()), out.data (), n);
    return out;
}

std::string editorLanguage ()
{
    std::string saved;
    std::ifstream input (windowsData () / "language.txt");
    input >> saved;
    for (auto code : {"en", "de", "fr", "es", "it", "pt", "ja", "zh", "ru"})
        if (saved == code) return code;
    wchar_t locale[LOCALE_NAME_MAX_LENGTH] {};
    LCIDToLocaleName (MAKELCID (GetUserDefaultUILanguage (), SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0);
    return Editor::language (std::string (locale, locale + wcslen (locale)));
}

nlohmann::json readPolicy ()
{
    auto file = windowsData () / "access.json";
    std::error_code error;
    if (!std::filesystem::exists (file, error) && !error) return nlohmann::json::object ();
    std::ifstream in (file);
    if (!in) return nullptr;
    auto policy = nlohmann::json::parse (in, nullptr, false);
    return policy.is_object () ? policy : nlohmann::json ();
}

bool changePolicy (const char* key, const nlohmann::json& value)
{
    auto file = windowsData () / "access.json";
    std::filesystem::create_directories (file.parent_path ());
    // Same nonblocking lock as the Windows companion. Read only after acquiring it.
    WinFiles::Handle lock (CreateFileW ((file.wstring () + L".lock").c_str (), GENERIC_READ | GENERIC_WRITE,
        0, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info {};
    if (!lock || !WinFiles::regular (lock.value, info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    auto policy = readPolicy ();
    if (!policy.is_object () || Tools::accessJson ().contains ("error")) return false;
    policy[key] = value;
    // Exclusive creation and same-directory replacement keep readers off partial JSON.
    auto temp = file.wstring () + L"." + std::to_wstring (GetCurrentProcessId ()) + L"." + std::to_wstring (GetTickCount64 ()) + L".tmp";
    WinFiles::writeNew (std::filesystem::path (temp).u8string (), policy.dump (2));
    bool saved = MoveFileExW (temp.c_str (), file.c_str (), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!saved) DeleteFileW (temp.c_str ());
    return saved;
}
} // namespace

class SettingsEditor final : public Steinberg::CPluginView, public Steinberg::IPlugViewContentScaleSupport
{
    enum Control { Logo = 90, ProjectHeading, SettingsHeading, Divider1, Divider2, FormTitle, Title = 100, Status, Client, Pause, Access, Mode, Notice, Permissions, Changes, References, Auditions, Language, Settings, Help, Problem };
    HWND panel = nullptr;
    HFONT font = nullptr, heading = nullptr, small = nullptr, symbols = nullptr;
    HICON logo = nullptr;
    HBRUSH background = nullptr, fieldBackground = nullptr;
    COLORREF bg = RGB (31, 31, 31), fg = RGB (232, 232, 232), muted = RGB (166, 166, 166), line = RGB (62, 62, 62), field = RGB (52, 52, 52);
    bool highContrast = false;
    std::vector<int> separators;
    float scale = 1;
    std::string language;
    Editor::State state;
    bool layingOut = false, changed = false;
    // Keys belong to the editor only after Tab moved the focus. After a mouse click Space still starts playback.
    bool keyboard = false, browsing = false;
    UINT held = 0;
    ULONGLONG heldAt = 0;
    int opened = -1;
    int scroll = 0;
    std::vector<int> controls;
    std::vector<std::pair<int, Editor::Field>> inputs;
    std::shared_ptr<Editor::Workflows> workflows;
    std::shared_ptr<Editor::WorkflowResult> result;
    bool inForm = false;
    static constexpr int Back = 1999, FormBase = 2000;
    static std::string utf8 (const std::wstring& text) {
        int n = WideCharToMultiByte (CP_UTF8, 0, text.data (), int (text.size ()), nullptr, 0, nullptr, nullptr);
        std::string out (n, 0); WideCharToMultiByte (CP_UTF8, 0, text.data (), int (text.size ()), out.data (), n, nullptr, nullptr); return out;
    }
    void clearForm () {
        for (auto id : controls) if (id >= Back) DestroyWindow (child (id));
        controls.erase (std::remove_if (controls.begin (), controls.end (), [] (int id) { return id >= Back; }), controls.end ());
        inputs.clear ();
    }
    void display (const Editor::Form& form) {
        if (!form.copy.empty () && OpenClipboard (panel)) {
            auto value = wide (form.copy); auto memory = GlobalAlloc (GMEM_MOVEABLE, (value.size () + 1) * sizeof (wchar_t));
            if (memory) { auto bytes = GlobalLock (memory); if (bytes) { memcpy (bytes, value.c_str (), (value.size () + 1) * sizeof (wchar_t)); GlobalUnlock (memory); EmptyClipboard (); if (!SetClipboardData (CF_UNICODETEXT, memory)) GlobalFree (memory); } else GlobalFree (memory); }
            CloseClipboard ();
        }
        text (Status, L"");
        if (form.keep) return;
        clearForm (); inForm = true; scroll = 0;
        for (int id = Client; id <= Problem; ++id) ShowWindow (child (id), SW_HIDE);
        ShowWindow (child (ProjectHeading), SW_HIDE); ShowWindow (child (SettingsHeading), SW_HIDE);
        text (Status, L"");
        text (FormTitle, wide (form.title)); ShowWindow (child (FormTitle), SW_SHOW);
        control (Back, L"BUTTON", tr ("Back", "Zurück"), WS_TABSTOP);
        int id = FormBase;
        for (auto field : form.fields) {
            if (field.kind == "input" || field.kind == "select") control (id++, L"STATIC", wide (field.label), SS_NOPREFIX);
            auto kind = field.kind;
            control (id, kind == "input" ? L"EDIT" : kind == "select" ? L"COMBOBOX" : kind == "label" ? L"STATIC" : L"BUTTON",
                     wide (kind == "input" ? field.value.get<std::string> () : kind == "select" ? "" : field.label),
                     kind == "input" ? WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL : kind == "select" ? WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL :
                     kind == "check" ? WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE : kind == "button" ? WS_TABSTOP | BS_MULTILINE : SS_NOPREFIX);
            if (kind == "select") { for (auto& option : field.options) SendMessageW (child (id), CB_ADDSTRING, 0, LPARAM (wide (option).c_str ())); SendMessageW (child (id), CB_SETCURSEL, field.value.get<int> (), 0); }
            if (kind == "check") SendMessageW (child (id), BM_SETCHECK, field.value.get<bool> () ? BST_CHECKED : BST_UNCHECKED, 0);
            if (kind == "input") SendMessageW (child (id), EM_SETLIMITTEXT, 1800, 0);
            EnableWindow (child (id), field.enabled); inputs.emplace_back (id++, std::move (field));
        }
        fonts (); layout (); SetFocus (child (Back));
    }
    Editor::json values () {
        auto data = Editor::json::object ();
        for (auto& [id, field] : inputs) {
            if (field.kind == "select") data[field.id] = int (SendMessageW (child (id), CB_GETCURSEL, 0, 0));
            if (field.kind == "check") data[field.id] = SendMessageW (child (id), BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (field.kind == "input") { std::wstring value (GetWindowTextLengthW (child (id)) + 1, 0); GetWindowTextW (child (id), value.data (), int (value.size ())); value.resize (wcslen (value.c_str ())); data[field.id] = utf8 (value); }
        }
        return data;
    }
    void launch (std::string action, Editor::json data = Editor::json::object ()) {
        if (!workflows) workflows = Editor::makeWorkflows (language);
        if (!result) result = std::make_shared<Editor::WorkflowResult> ();
        Editor::submit (result, workflows, action, data);
        text (Status, tr ("Working…", "Bitte warten…")); layout ();
        for (int id : controls) if (GetWindowLongPtrW (child (id), GWL_STYLE) & WS_TABSTOP) EnableWindow (child (id), FALSE);
        SetTimer (panel, 1, 80, nullptr);
    }
    void poll () {
        if (result) {
            Editor::Form form; bool ready;
            { std::lock_guard<std::mutex> lock (result->mutex); if (result->busy) return; ready = result->ready; if (ready) { form = std::move (result->form); result->ready = false; } }
            if (ready) { for (int id : controls) EnableWindow (child (id), TRUE); for (auto& [id, field] : inputs) EnableWindow (child (id), field.enabled); display (form); SetTimer (panel, 1, 2000, nullptr); }
        }
        if (!inForm) refresh ();
    }
    void workflowCommand (int id, int notification) {
        if (id == Back) { clearForm (); inForm = false; workflows.reset (); result.reset (); scroll = 0; for (int i = Status; i <= Problem; ++i) ShowWindow (child (i), SW_SHOW); ShowWindow (child (ProjectHeading), SW_SHOW); ShowWindow (child (SettingsHeading), SW_SHOW); ShowWindow (child (FormTitle), SW_HIDE); refresh (); layout (); return; }
        auto found = std::find_if (inputs.begin (), inputs.end (), [&] (const auto& entry) { return entry.first == id; });
        if (found == inputs.end ()) return;
        auto field = found->second; auto data = values (); std::string action = field.id;
        if ((action == "take" && notification == CBN_SELCHANGE) || (action == "match" && notification == BN_CLICKED)) { launch ("playback", data); return; }
        if (field.kind != "button" || notification != BN_CLICKED) return;
        if (action == "pick-reference") {
            wchar_t path[32768] {}; OPENFILENAMEW dialog {sizeof dialog}; dialog.hwndOwner = panel; dialog.lpstrFile = path; dialog.nMaxFile = 32768;
            dialog.lpstrFilter = L"Audio\0*.wav;*.wave;*.aif;*.aiff\0\0"; dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW (&dialog)) return;
            if (MessageBoxW (panel, (tr ("Allow excerpts for ", "Ausschnitte erlauben für ") + std::wstring (path) + L"?").c_str (), L"MCP for Cubase", MB_YESNO | MB_DEFBUTTON2) != IDYES) return;
            action = "reference"; data = {{"path", utf8 (path)}, {"label", std::filesystem::path (path).filename ().u8string ()}};
        }
        if (action == "choose" && MessageBoxW (panel, (tr ("Choose take ", "Take wählen  ") + std::wstring (1, wchar_t ('A' + data.value ("take", 0))) + L"?").c_str (), L"MCP for Cubase", MB_YESNO | MB_DEFBUTTON2) != IDYES) return;
        launch (action, data);
    }


    struct WindowClass {
        HINSTANCE module = nullptr;
        ATOM atom = 0;
        WindowClass () {
            GetModuleHandleExW (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR> (&procedure), &module);
            WNDCLASSEXW wc {sizeof wc};
            wc.hInstance = module;
            wc.lpfnWndProc = procedure;
            wc.lpszClassName = L"CubaseMCPSettingsEditor";
            wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
            wc.hbrBackground = GetSysColorBrush (COLOR_WINDOW);
            atom = RegisterClassExW (&wc);
        }
        ~WindowClass () { if (atom) UnregisterClassW (MAKEINTATOM (atom), module); }
    };
    static WindowClass& windowClass () { static WindowClass wc; return wc; }
    int px (int value) const { return int (std::lround (value * scale)); }
    std::wstring tr (const char* en, const char* de) const { return wide (Editor::translate (language, en, de)); }
    HWND child (int id) const { return GetDlgItem (panel, id); }
    void tab (bool backwards) {
        std::vector<HWND> order;
        for (auto id : controls) if ((GetWindowLongPtrW (child (id), GWL_STYLE) & WS_VISIBLE) && IsWindowEnabled (child (id)) && (GetWindowLongPtrW (child (id), GWL_STYLE) & WS_TABSTOP)) order.push_back (child (id));
        std::sort (order.begin (), order.end (), [] (HWND a, HWND b) { RECT ra {}, rb {}; GetWindowRect (a, &ra); GetWindowRect (b, &rb); return ra.top == rb.top ? ra.left < rb.left : ra.top < rb.top; });
        if (order.empty ()) return;
        if (dropped (GetFocus ())) closeList (GetFocus (), false);
        keyboard = true;
        auto current = std::find (order.begin (), order.end (), GetFocus ());
        int at = current == order.end () ? (backwards ? 0 : -1) : int (current - order.begin ());
        HWND next = order[(at + (backwards ? -1 : 1) + int (order.size ())) % order.size ()]; SetFocus (next);
        RECT r {}, area {}; GetWindowRect (next, &r); GetClientRect (panel, &area);
        MapWindowPoints (nullptr, panel, reinterpret_cast<POINT*> (&r), 2);
        int delta = r.top < 0 ? r.top : r.bottom > area.bottom ? r.bottom - area.bottom : 0;
        if (delta) { scroll += delta; layout (); }
    }
    static bool isClass (HWND item, const wchar_t* name) { wchar_t kind[32] {}; GetClassNameW (item, kind, 32); return _wcsicmp (kind, name) == 0; }
    static bool dropped (HWND item) { return item && isClass (item, L"ComboBox") && SendMessageW (item, CB_GETDROPPEDSTATE, 0, 0); }
    bool ownsKeys (HWND item) const {
        return item && IsChild (panel, item) && IsWindowEnabled (item) && (keyboard || isClass (item, L"Edit") || dropped (item));
    }
    void closeList (HWND list, bool accept) {
        int picked = int (SendMessageW (list, CB_GETCURSEL, 0, 0)), before = opened;
        browsing = true;
        SendMessageW (list, CB_SHOWDROPDOWN, FALSE, 0);
        SendMessageW (list, CB_SETCURSEL, accept ? picked : before, 0);
        browsing = false;
        if (accept && picked != before) SendMessageW (panel, WM_COMMAND, MAKEWPARAM (GetDlgCtrlID (list), CBN_SELCHANGE), LPARAM (list));
    }
    // Both key routes end here: native messages and the VST3 calls Cubase makes before its own key commands.
    bool pressed (UINT key) {
        HWND item = GetFocus ();
        if (!ownsKeys (item)) return false;
        bool repeated = held == key && GetTickCount64 () - heldAt < 700;
        held = key; heldAt = GetTickCount64 ();
        if (isClass (item, L"Button")) {
            if (key != VK_SPACE && key != VK_RETURN) return false;
            // BM_CLICK sends a mouse press of its own, which must not end keyboard use.
            if (!repeated) { SendMessageW (item, BM_CLICK, 0, 0); keyboard = true; }
            return true;
        }
        if (!isClass (item, L"ComboBox")) return false;
        bool move = key == VK_UP || key == VK_DOWN || key == VK_HOME || key == VK_END || key == VK_PRIOR || key == VK_NEXT;
        if (!dropped (item)) {
            if (key != VK_UP && key != VK_DOWN && key != VK_SPACE && key != VK_RETURN) return false;
            if (!repeated) SendMessageW (item, CB_SHOWDROPDOWN, TRUE, 0);
            return true;
        }
        // Moving through the list only previews. Otherwise the arrows would pass through full access on the way.
        if (move) {
            int count = int (SendMessageW (item, CB_GETCOUNT, 0, 0)), at = int (SendMessageW (item, CB_GETCURSEL, 0, 0));
            at = key == VK_HOME || key == VK_PRIOR ? 0 : key == VK_END || key == VK_NEXT ? count - 1 : at + (key == VK_UP ? -1 : 1);
            SendMessageW (item, CB_SETCURSEL, std::max (0, std::min (count - 1, at)), 0);
            return true;
        }
        if (key != VK_SPACE && key != VK_RETURN && key != VK_ESCAPE) return false;
        if (!repeated) closeList (item, key != VK_ESCAPE);
        return true;
    }
    void drawButton (HWND button, HDC dc, RECT bounds, bool pressed, bool focused, bool hovered) {
        int id = GetDlgCtrlID (button); bool enabled = IsWindowEnabled (button);
        bool navigation = (id >= Permissions && id <= Help) || id == Back;
        bool toggle = id == Pause;
        bool checkbox = !toggle && (GetWindowLongPtrW (button, GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX;
        COLORREF fill = navigation ? (hovered || pressed ? field : bg) : pressed ? line : field;
        HBRUSH brush = CreateSolidBrush (fill); FillRect (dc, &bounds, background);
        auto oldBrush = SelectObject (dc, brush); auto oldPen = SelectObject (dc, GetStockObject (NULL_PEN));
        if (!toggle && !checkbox) RoundRect (dc, bounds.left, bounds.top, bounds.right, bounds.bottom, px (7), px (7));
        SelectObject (dc, oldBrush); SelectObject (dc, oldPen); DeleteObject (brush);
        SetBkMode (dc, TRANSPARENT); SetTextColor (dc, enabled ? fg : muted); SelectObject (dc, font);
        wchar_t label[2048] {}; GetWindowTextW (button, label, 2048);
        RECT words = bounds; words.left += px (navigation ? 28 : 10); words.right -= px (navigation ? 20 : 10);
        if (checkbox) { words.left = bounds.left + px (26); words.right = bounds.right; }
        if (toggle) { words.left = bounds.left; words.right = bounds.right - px (44); }
        RECT measure = words; DrawTextW (dc, label, -1, &measure, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        words.top += std::max (0L, (bounds.bottom - bounds.top - (measure.bottom - measure.top)) / 2);
        DrawTextW (dc, label, -1, &words, DT_WORDBREAK | DT_NOPREFIX | (navigation || toggle || checkbox ? DT_LEFT : DT_CENTER));
        if (navigation) {
            wchar_t icon = id == Permissions ? 0xE72E : id == Changes ? 0xE81C : id == References ? 0xE8A5 : id == Auditions ? 0xE7F6 : id == Language ? 0xE774 : id == Settings ? 0xE713 : id == Back ? 0xE72B : 0xE9D9;
            SelectObject (dc, symbols); SetTextColor (dc, muted);
            RECT r {px (5), bounds.top, px (23), bounds.bottom}; DrawTextW (dc, &icon, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (id != Back) { wchar_t chevron = 0xE76C; r = {bounds.right - px (16), bounds.top, bounds.right - px (3), bounds.bottom}; DrawTextW (dc, &chevron, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE); }
        }
        if (checkbox) {
            bool on = SendMessageW (button, BM_GETCHECK, 0, 0) == BST_CHECKED;
            int top = bounds.top + (bounds.bottom - bounds.top - px (16)) / 2;
            auto boxBrush = CreateSolidBrush (on && enabled ? RGB (44, 115, 201) : field);
            auto boxPen = CreatePen (PS_SOLID, px (1), muted);
            oldBrush = SelectObject (dc, boxBrush); oldPen = SelectObject (dc, boxPen);
            RoundRect (dc, px (1), top, px (17), top + px (16), px (3), px (3));
            SelectObject (dc, oldBrush); SelectObject (dc, oldPen); DeleteObject (boxBrush); DeleteObject (boxPen);
            if (on) {
                auto mark = CreatePen (PS_SOLID, px (2), enabled ? RGB (255, 255, 255) : muted);
                oldPen = SelectObject (dc, mark); MoveToEx (dc, px (4), top + px (8), nullptr);
                LineTo (dc, px (7), top + px (11)); LineTo (dc, px (14), top + px (4));
                SelectObject (dc, oldPen); DeleteObject (mark);
            }
        }
        if (toggle) {
            bool on = SendMessageW (button, BM_GETCHECK, 0, 0) == BST_CHECKED;
            RECT r {bounds.right - px (40), bounds.top + (bounds.bottom - bounds.top - px (20)) / 2, bounds.right, 0}; r.bottom = r.top + px (20);
            HBRUSH track = CreateSolidBrush (on ? RGB (44, 115, 201) : RGB (78, 78, 78)); oldBrush = SelectObject (dc, track); oldPen = SelectObject (dc, GetStockObject (NULL_PEN));
            RoundRect (dc, r.left, r.top, r.right, r.bottom, px (20), px (20)); SelectObject (dc, GetStockObject (WHITE_BRUSH));
            int x = on ? r.right - px (18) : r.left + px (2); Ellipse (dc, x, r.top + px (2), x + px (16), r.bottom - px (2));
            SelectObject (dc, oldBrush); SelectObject (dc, oldPen); DeleteObject (track);
        }
        if (focused) { RECT focus = bounds; InflateRect (&focus, -px (2), -px (2)); DrawFocusRect (dc, &focus); }
    }
    static LRESULT CALLBACK controlProcedure (HWND hwnd, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
        auto self = reinterpret_cast<SettingsEditor*> (data);
        if (id == 2 && !self->highContrast && (message == WM_PAINT || message == WM_PRINTCLIENT)) {
            PAINTSTRUCT paint {}; HDC dc = message == WM_PAINT ? BeginPaint (hwnd, &paint) : HDC (w); RECT r {}; GetClientRect (hwnd, &r);
            self->drawButton (hwnd, dc, r, false, self->keyboard && GetFocus () == hwnd, false); if (message == WM_PAINT) EndPaint (hwnd, &paint); return 0;
        }
        if (message == WM_MOUSEMOVE) { TRACKMOUSEEVENT track {sizeof track, TME_LEAVE, hwnd, 0}; TrackMouseEvent (&track); InvalidateRect (hwnd, nullptr, FALSE); }
        if (message == WM_MOUSELEAVE || message == WM_SETFOCUS || message == WM_KILLFOCUS || message == BM_SETCHECK) InvalidateRect (hwnd, nullptr, FALSE);
        if (message == WM_GETDLGCODE) return DefSubclassProc (hwnd, message, w, l) | DLGC_WANTTAB | (self->ownsKeys (hwnd) ? DLGC_WANTALLKEYS : 0);
        if (message == WM_LBUTTONDOWN) self->keyboard = false;
        if (message == WM_KEYUP) self->held = 0;
        if (message == WM_KEYDOWN && w == VK_TAB) { self->tab ((GetKeyState (VK_SHIFT) & 0x8000) != 0); return 0; }
        if (message == WM_KEYDOWN && self->pressed (UINT (w))) return 0;
        if (message == WM_NCDESTROY) RemoveWindowSubclass (hwnd, controlProcedure, id);
        return DefSubclassProc (hwnd, message, w, l);
    }
    void text (int id, const std::wstring& value) {
        wchar_t old[1024] {};
        GetWindowTextW (child (id), old, 1024);
        if (value != old) { SetWindowTextW (child (id), value.c_str ()); changed = true; }
    }
    void control (int id, const wchar_t* type, const std::wstring& label, DWORD style = 0) {
        if (wcscmp (type, L"BUTTON") == 0 && (style & BS_TYPEMASK) == BS_PUSHBUTTON && !highContrast) style = (style & ~BS_TYPEMASK) | BS_OWNERDRAW;
        HWND item = CreateWindowExW (0, type, label.c_str (), WS_CHILD | WS_VISIBLE | style, 0, 0, 1, 1,
                         panel, reinterpret_cast<HMENU> (INT_PTR (id)), windowClass ().module, nullptr);
        if (wcscmp (type, L"EDIT") == 0) SetWindowTheme (item, L"", L"");
        if (wcscmp (type, L"COMBOBOX") == 0 && !highContrast) SetWindowTheme (item, L"DarkMode_CFD", nullptr);
        controls.push_back (id);
        if (style & WS_TABSTOP) SetWindowSubclass (item, controlProcedure, wcscmp (type, L"BUTTON") == 0 && (style & BS_TYPEMASK) == BS_AUTOCHECKBOX ? 2 : 1, DWORD_PTR (this));
    }
    void fonts () {
        HFONT old = font, oldHeading = heading, oldSmall = small, oldSymbols = symbols;
        font = CreateFontW (-px (13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        heading = CreateFontW (-px (16), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        small = CreateFontW (-px (12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        symbols = CreateFontW (-px (14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
        for (int i : controls) SendMessageW (child (i), WM_SETFONT, WPARAM (i == Title || i == FormTitle ? heading : i == Status || i == Client || i == Notice || i == ProjectHeading || i == SettingsHeading ? small : font), TRUE);
        if (old) DeleteObject (old);
        if (oldHeading) DeleteObject (oldHeading);
        if (oldSmall) DeleteObject (oldSmall); if (oldSymbols) DeleteObject (oldSymbols);
        if (logo) DestroyIcon (logo);
        logo = HICON (LoadImageW (windowClass ().module, MAKEINTRESOURCEW (101), IMAGE_ICON, px (34), px (34), LR_DEFAULTCOLOR));
        SendMessageW (child (Logo), STM_SETICON, WPARAM (logo), 0);
    }
    void layout () {
        if (!panel || layingOut) return;
        layingOut = true;
        RECT area {}; GetClientRect (panel, &area);
        int width = std::max (1L, area.right - px (28)), y = px (14); separators.clear ();
        HDC dc = GetDC (panel); HGDIOBJ old = SelectObject (dc, font);
        auto move = [&] (int id, int x, int top, int w, int h) { MoveWindow (child (id), x, top - scroll, w, h, TRUE); };
        auto measure = [&] (int id, int w, HFONT face) {
            wchar_t label[4096] {}; GetWindowTextW (child (id), label, 4096); if (!*label) return 0;
            SelectObject (dc, face); RECT r {0, 0, w, 0}; DrawTextW (dc, label, -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX); return int (r.bottom);
        };
        move (Logo, px (14), y, px (34), px (34));
        int titleHeight = std::max (px (20), measure (Title, width - px (44), heading));
        move (Title, px (58), y, width - px (44), titleHeight);
        int statusHeight = measure (Status, width - px (44), small);
        move (Status, px (58), y + titleHeight, width - px (44), statusHeight);
        y += std::max (px (38), titleHeight + statusHeight) + px (12);
        auto separator = [&] { separators.push_back (y); y += px (14); };
        auto row = [&] (int id) {
            if (!(GetWindowLongPtrW (child (id), GWL_STYLE) & WS_VISIBLE)) return;
            wchar_t kind[32] {}; GetClassNameW (child (id), kind, 32);
            bool combo = wcscmp (kind, L"ComboBox") == 0, input = wcscmp (kind, L"Edit") == 0, button = wcscmp (kind, L"Button") == 0;
            bool nav = (id >= Permissions && id <= Help) || id == Back;
            bool caption = id == ProjectHeading || id == SettingsHeading || id == Client || id == Notice;
            int height = measure (id, width - px (nav ? 48 : id == Pause ? 46 : button && (GetWindowLongPtrW (child (id), GWL_STYLE) & BS_TYPEMASK) == BS_AUTOCHECKBOX ? 26 : button ? 24 : 0), caption ? small : id == FormTitle ? heading : font);
            if (combo || input) height = px (28);
            else if (button) height = std::max (px (30), height + px (10));
            if (!height) { move (id, px (14), y, width, 0); return; }
            move (id, px (14), y, width, combo ? px (220) : height); y += height + px (nav ? 2 : 7);
        };
        if (!inForm) {
            row (Client); y += px (5); separator ();
            row (Pause); y += px (4); row (Access); row (Mode); row (Notice); y += px (8); separator ();
            row (ProjectHeading); row (Changes); row (References); row (Auditions); y += px (12); separator ();
            row (SettingsHeading); row (Permissions); row (Language); row (Settings); row (Help); row (Problem);
        } else {
            separator (); row (Back); y += px (10); row (FormTitle); y += px (12);
            for (int id : controls) if (id >= FormBase) row (id);
        }
        y += px (12);
        SelectObject (dc, old); ReleaseDC (panel, dc);
        SCROLLINFO si {sizeof si, SIF_RANGE | SIF_PAGE | SIF_POS, 0, y - 1, UINT (area.bottom), scroll};
        SetScrollInfo (panel, SB_VERT, &si, TRUE);
        int actual = GetScrollPos (panel, SB_VERT);
        layingOut = false;
        RECT after {}; GetClientRect (panel, &after);
        if (actual != scroll || after.right != area.right) { scroll = actual; layout (); }
        changed = false;
        InvalidateRect (panel, nullptr, TRUE);
    }
    void refresh () {
        try {
            state = Editor::state (readPolicy (), Tools::accessJson (), Tools::clientActivity (),
                                   mcpServerListening (), getenv ("CUBASE_MCP_ACCESS"), language);
            text (Status, L"• " + wide (state.status)); text (Client, wide (state.client)); text (Notice, wide (state.notice));
            EnableWindow (child (Pause), state.valid); EnableWindow (child (Mode), state.modeEnabled);
            SendMessageW (child (Pause), BM_SETCHECK, state.paused ? BST_CHECKED : BST_UNCHECKED, 0);
            if (!SendMessageW (child (Mode), CB_GETDROPPEDSTATE, 0, 0) && SendMessageW (child (Mode), CB_GETCURSEL, 0, 0) != state.mode)
                SendMessageW (child (Mode), CB_SETCURSEL, state.mode, 0);
        } catch (...) {
            EnableWindow (child (Pause), FALSE); EnableWindow (child (Mode), FALSE);
            text (Notice, tr ("Settings unavailable", "Einstellungen nicht verfügbar"));
        }
        if (changed) layout ();
    }
    void command (int id, int notification) {
        if (id >= Back) { workflowCommand (id, notification); return; }
        if (id >= Permissions && id <= Language) { const char* pages[] = {"permissions", "changes", "references", "auditions", "language"}; launch (std::string ("page:") + pages[id - Permissions]); return; }
        if (id == Settings || id == Help) {
            auto app = windowsData () / L"runtime/companion/Cubase MCP.exe";
            SHELLEXECUTEINFOW open {sizeof open};
            open.fMask = SEE_MASK_FLAG_NO_UI; open.hwnd = panel; open.lpFile = app.c_str ();
            open.lpParameters = id == Settings ? L"--settings assistants" : L"--settings troubleshooting";
            open.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW (&open)) text (Problem, tr ("Install the optional companion app.", "Installiere die optionale Begleit-App."));
            else text (Problem, L"");
            layout (); return;
        }
        if ((id != Pause || notification != BN_CLICKED) && (id != Mode || notification != CBN_SELCHANGE)) return;
        bool saved = false;
        try {
            if (id == Pause && state.valid) saved = changePolicy ("paused", SendMessageW (child (Pause), BM_GETCHECK, 0, 0) == BST_CHECKED);
            int index = int (SendMessageW (child (Mode), CB_GETCURSEL, 0, 0));
            if (id == Mode && state.modeEnabled && index >= 0 && index < 4) saved = changePolicy ("default", Editor::modes[index]);
        } catch (...) {}
        text (Problem, saved ? L"" : tr ("Could not save. Try again.", "Speichern fehlgeschlagen. Bitte erneut versuchen."));
        refresh ();
    }
    static LRESULT CALLBACK procedure (HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        auto self = reinterpret_cast<SettingsEditor*> (GetWindowLongPtrW (hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<SettingsEditor*> (reinterpret_cast<CREATESTRUCTW*> (l)->lpCreateParams);
            self->panel = hwnd; SetWindowLongPtrW (hwnd, GWLP_USERDATA, LONG_PTR (self));
        }
        if (self) {
            try {
                if (message == WM_ERASEBKGND) { RECT r {}; GetClientRect (hwnd, &r); FillRect (HDC (w), &r, self->background); return 1; }
                if (message == WM_PAINT) {
                    PAINTSTRUCT paint {}; HDC dc = BeginPaint (hwnd, &paint); RECT r {}; GetClientRect (hwnd, &r);
                    FillRect (dc, &paint.rcPaint, self->background); auto pen = CreatePen (PS_SOLID, 1, self->line); auto old = SelectObject (dc, pen);
                    for (int y : self->separators) { MoveToEx (dc, self->px (14), y - self->scroll, nullptr); LineTo (dc, r.right - self->px (14), y - self->scroll); }
                    SelectObject (dc, old); DeleteObject (pen); EndPaint (hwnd, &paint); return 0;
                }
                if (message == WM_DRAWITEM) {
                    auto draw = reinterpret_cast<DRAWITEMSTRUCT*> (l); POINT mouse {}; GetCursorPos (&mouse); ScreenToClient (draw->hwndItem, &mouse);
                    self->drawButton (draw->hwndItem, draw->hDC, draw->rcItem, draw->itemState & ODS_SELECTED, self->keyboard && (draw->itemState & ODS_FOCUS), PtInRect (&draw->rcItem, mouse)); return TRUE;
                }
                if (message == WM_TIMER) { self->poll (); return 0; }
                if (message == WM_SIZE) { self->layout (); return 0; }
                if (message == WM_COMMAND && HIWORD (w) == CBN_DROPDOWN && isClass (HWND (l), L"ComboBox")) self->opened = int (SendMessageW (HWND (l), CB_GETCURSEL, 0, 0));
                if (message == WM_COMMAND && self->browsing) return 0;
                if (message == WM_COMMAND) { self->command (LOWORD (w), HIWORD (w)); return 0; }
                if (message == WM_VSCROLL || message == WM_MOUSEWHEEL) {
                    int next = self->scroll;
                    if (message == WM_MOUSEWHEEL) next -= GET_WHEEL_DELTA_WPARAM (w) * self->px (36) / WHEEL_DELTA;
                    else switch (LOWORD (w)) {
                        case SB_LINEUP: next -= self->px (24); break;
                        case SB_LINEDOWN: next += self->px (24); break;
                        case SB_PAGEUP: next -= self->px (200); break;
                        case SB_PAGEDOWN: next += self->px (200); break;
                        case SB_THUMBTRACK: { SCROLLINFO si {sizeof si, SIF_TRACKPOS}; GetScrollInfo (hwnd, SB_VERT, &si); next = si.nTrackPos; break; }
                    }
                    SetScrollPos (hwnd, SB_VERT, next, TRUE); self->scroll = GetScrollPos (hwnd, SB_VERT); self->layout (); return 0;
                }
                if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX || message == WM_CTLCOLORBTN) {
                    auto dc = reinterpret_cast<HDC> (w); int id = GetDlgCtrlID (reinterpret_cast<HWND> (l));
                    bool input = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX || id == Mode;
                    SetBkColor (dc, input ? self->field : self->bg);
                    COLORREF color = id == Problem ? RGB (255, 140, 140) : id == Status && !self->inForm ? (self->state.paused || self->state.mode == 3 || !mcpServerListening () ? RGB (255, 202, 130) : RGB (112, 214, 137)) : id == Notice && self->state.warning ? RGB (255, 202, 130) :
                        id == Client || id == ProjectHeading || id == SettingsHeading ? self->muted : self->fg;
                    SetTextColor (dc, self->highContrast ? self->fg : color); return LRESULT (input ? self->fieldBackground : self->background);
                }
            } catch (...) { /* Never unwind through the host's window procedure. */ }
            if (message == WM_NCDESTROY) { KillTimer (hwnd, 1); self->panel = nullptr; SetWindowLongPtrW (hwnd, GWLP_USERDATA, 0); }
        }
        return DefWindowProcW (hwnd, message, w, l);
    }
public:
    SettingsEditor () : language (editorLanguage ()) {
        HIGHCONTRASTW contrast {sizeof contrast}; highContrast = SystemParametersInfoW (SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON);
        if (highContrast) { bg = GetSysColor (COLOR_WINDOW); fg = GetSysColor (COLOR_WINDOWTEXT); muted = fg; line = fg; field = bg; }
        background = CreateSolidBrush (bg); fieldBackground = CreateSolidBrush (field);
        setRect (Steinberg::ViewRect (0, 0, 288, 640));
    }
    ~SettingsEditor () override { removed (); if (font) DeleteObject (font); if (heading) DeleteObject (heading); if (small) DeleteObject (small); if (symbols) DeleteObject (symbols); if (logo) DestroyIcon (logo); DeleteObject (background); DeleteObject (fieldBackground); }
    DEFINE_INTERFACES
        DEF_INTERFACE (Steinberg::IPlugViewContentScaleSupport)
    END_DEFINE_INTERFACES (Steinberg::CPluginView)
    REFCOUNT_METHODS (Steinberg::CPluginView)

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) override {
        return type && !std::strcmp (type, Steinberg::kPlatformTypeHWND) ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) override {
        if (!parent || panel || !IsWindow (HWND (parent)) || isPlatformTypeSupported (type) != Steinberg::kResultTrue ||
            GetWindowThreadProcessId (HWND (parent), nullptr) != GetCurrentThreadId ()) return Steinberg::kInvalidArgument;
        auto& wc = windowClass ();
        if (!wc.atom || !CreateWindowExW (WS_EX_CONTROLPARENT, MAKEINTATOM (wc.atom), L"MCP for Cubase", WS_CHILD | WS_VISIBLE | WS_VSCROLL,
            0, 0, rect.getWidth (), rect.getHeight (), HWND (parent), nullptr, wc.module, this)) return Steinberg::kResultFalse;
        if (!highContrast) SetWindowTheme (panel, L"DarkMode_Explorer", nullptr);
        control (Logo, L"STATIC", L"", SS_ICON);
        control (FormTitle, L"STATIC", L"", SS_NOPREFIX); ShowWindow (child (FormTitle), SW_HIDE);
        control (ProjectHeading, L"STATIC", tr ("Project", "Projekt"));
        control (SettingsHeading, L"STATIC", tr ("Settings", "Einstellungen"));
        control (Title, L"STATIC", L"MCP for Cubase"); control (Status, L"STATIC", L""); control (Client, L"STATIC", L"", SS_NOPREFIX);
        control (Pause, L"BUTTON", tr ("Pause AI", "KI pausieren"), WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE);
        control (Access, L"STATIC", tr ("Default access", "Standardzugriff"));
        control (Mode, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL);
        for (const auto& label : {tr ("Read only", "Nur lesen"), tr ("Edit together", "Mitarbeiten"),
                                 tr ("Full access", "Vollzugriff"), tr ("Blocked", "Gesperrt")})
            SendMessageW (child (Mode), CB_ADDSTRING, 0, LPARAM (label.c_str ()));
        control (Notice, L"STATIC", L"");
        control (Permissions, L"BUTTON", tr ("Permissions", "Berechtigungen"), WS_TABSTOP | BS_MULTILINE);
        control (Changes, L"BUTTON", tr ("Latest changes", "Letzte Änderungen"), WS_TABSTOP | BS_MULTILINE);
        control (References, L"BUTTON", tr ("References", "Referenzen"), WS_TABSTOP | BS_MULTILINE);
        control (Auditions, L"BUTTON", tr ("Blind comparison", "Blindvergleich"), WS_TABSTOP | BS_MULTILINE);
        control (Language, L"BUTTON", tr ("Language", "Sprache"), WS_TABSTOP | BS_MULTILINE);
        control (Settings, L"BUTTON", tr ("Assistants", "Assistenten"), WS_TABSTOP | BS_MULTILINE);
        control (Help, L"BUTTON", tr ("Troubleshooting", "Fehlersuche"), WS_TABSTOP | BS_MULTILINE);
        control (Problem, L"STATIC", L"");
        fonts (); refresh (); SetTimer (panel, 1, 2000, nullptr);
        return CPluginView::attached (parent, type);
    }
    Steinberg::tresult PLUGIN_API removed () override {
        if (result) { std::lock_guard<std::mutex> lock (result->mutex); result->closed = true; }
        result.reset (); workflows.reset ();
        if (panel) { KillTimer (panel, 1); DestroyWindow (panel); }
        controls.clear (); inputs.clear (); inForm = false; keyboard = false;
        scroll = 0;
        return CPluginView::removed ();
    }
    Steinberg::tresult PLUGIN_API canResize () override { return Steinberg::kResultTrue; }
    Steinberg::tresult PLUGIN_API onKeyDown (Steinberg::char16 key, Steinberg::int16 code, Steinberg::int16 modifiers) override {
        if (panel && (key == '\t' || code == Steinberg::KEY_TAB)) {
            tab ((modifiers & Steinberg::kShiftKey) != 0);
            return Steinberg::kResultTrue;
        }
        UINT native = 0;
        switch (code) {
            case Steinberg::KEY_SPACE: native = VK_SPACE; break;
            case Steinberg::KEY_RETURN: case Steinberg::KEY_ENTER: native = VK_RETURN; break;
            case Steinberg::KEY_ESCAPE: native = VK_ESCAPE; break;
            case Steinberg::KEY_UP: native = VK_UP; break;
            case Steinberg::KEY_DOWN: native = VK_DOWN; break;
            case Steinberg::KEY_HOME: native = VK_HOME; break;
            case Steinberg::KEY_END: native = VK_END; break;
            case Steinberg::KEY_PAGEUP: native = VK_PRIOR; break;
            case Steinberg::KEY_PAGEDOWN: native = VK_NEXT; break;
            default: if (key == ' ') native = VK_SPACE;
        }
        bool command = modifiers & (Steinberg::kCommandKey | Steinberg::kControlKey | Steinberg::kAlternateKey);
        return panel && native && !command && pressed (native) ? Steinberg::kResultTrue : Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API onKeyUp (Steinberg::char16, Steinberg::int16, Steinberg::int16) override {
        held = 0;
        return Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API onFocus (Steinberg::TBool state) override {
        if (!state) keyboard = false;
        return Steinberg::kResultTrue;
    }
    Steinberg::tresult PLUGIN_API checkSizeConstraint (Steinberg::ViewRect* size) override {
        if (!size) return Steinberg::kInvalidArgument;
        size->right = size->left + std::max (px (188), size->getWidth ());
        size->bottom = size->top + std::max (px (400), size->getHeight ());
        return Steinberg::kResultTrue;
    }
    Steinberg::tresult PLUGIN_API onSize (Steinberg::ViewRect* size) override {
        if (!size || size->getWidth () <= 0 || size->getHeight () <= 0) return Steinberg::kInvalidArgument;
        if (panel) MoveWindow (panel, 0, 0, size->getWidth (), size->getHeight (), TRUE);
        return CPluginView::onSize (size);
    }
    Steinberg::tresult PLUGIN_API setContentScaleFactor (ScaleFactor factor) override {
        if (!std::isfinite (factor) || factor <= 0 || factor > 16) return Steinberg::kInvalidArgument;
        if (factor == scale) return Steinberg::kResultTrue;
        Steinberg::ViewRect size (0, 0, int (std::lround (rect.getWidth () * factor / scale)), int (std::lround (rect.getHeight () * factor / scale)));
        scale = factor;
        if (panel) fonts ();
        if (plugFrame) return plugFrame->resizeView (this, &size);
        return onSize (&size);
    }
};
Steinberg::IPlugView* makeSettingsEditor () { return new SettingsEditor (); }
} // namespace CubaseMcp
