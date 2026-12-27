// TS3 "Client Permissions" eklentisi (dark tema) -> clientperms_win64.dll
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <string>
#include <map>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <cstdio>

#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "teamspeak/public_rare_definitions.h"
#include "plugin_definitions.h"
#include "ts3_functions.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

#define EXPORT extern "C" __declspec(dllexport)

static TS3Functions ts3;
static char* g_pluginID = nullptr;
static HINSTANCE g_inst;
static char g_rcList[128] = {};
static char g_rc[128] = {};  // son ekle/sil isteğinin return code'u
static HWND volatile g_wnd = nullptr;
static HANDLE g_thread = nullptr;

struct Target { uint64 schid, dbid; std::wstring nick; uint64 channel = 0; };
struct PermName { unsigned id; std::wstring name; };
struct PermVal { uint64 schid, dbid; unsigned id; int value, skip, type; };
struct Value { bool has = false, hasGrant = false; int value = 0, skip = 0, grant = 0; std::wstring other; };

enum { WM_TARGET = WM_APP + 1, WM_NAME, WM_NAMES_DONE, WM_VAL, WM_VALS_DONE, WM_STATUS };
enum { ID_SEARCH = 100, ID_ONLY, ID_LIST, ID_VALUE, ID_GRANT, ID_SKIP, ID_APPLY, ID_DEL, ID_REFRESH };

// Yalnızca pencere thread'i kullanır
static Target g_target;
static std::map<unsigned, std::wstring> g_names;
static std::map<unsigned, Value> g_values;
static HWND hSearch, hOnly, hList, hValue, hGrant, hSkip, hStatus, hL1, hL2, hApply, hDel, hRef;
static HBRUSH g_bg, g_field;
static HFONT g_font;
static const COLORREF BG = RGB(30, 31, 34), FIELD = RGB(43, 45, 49), TXT = RGB(220, 221, 222);

static std::wstring widen(const char* s) {
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring w(n - 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}
static std::wstring lower(std::wstring s) { for (auto& c : s) c = towlower(c); return s; }
static std::wstring text(HWND h) { wchar_t b[256]; GetWindowTextW(h, b, 256); return b; }
static void status(const wchar_t* s) { SetWindowTextW(hStatus, s); }

template <class T> static void post(UINT msg, T* data) {
    HWND w = g_wnd;
    if (!w || !PostMessageW(w, msg, 0, (LPARAM)data)) delete data;
}

static void fill() {
    std::wstring q = lower(text(hSearch));
    bool only = SendMessageW(hOnly, BM_GETCHECK, 0, 0) == BST_CHECKED;
    int top = ListView_GetTopIndex(hList);
    SendMessageW(hList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(hList);
    int row = 0;
    for (auto& p : g_names) {
        auto it = g_values.find(p.first);
        bool set = it != g_values.end();
        if ((only && !set) || (!q.empty() && lower(p.second).find(q) == std::wstring::npos)) continue;
        LVITEMW item = {};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = row;
        item.lParam = p.first;
        item.pszText = (LPWSTR)p.second.c_str();
        ListView_InsertItem(hList, &item);
        if (set) {
            const Value& v = it->second;
            std::wstring a = v.has ? std::to_wstring(v.value) : L"";
            std::wstring b = v.skip ? L"✔" : L"";
            std::wstring c = v.hasGrant ? std::to_wstring(v.grant) : L"";
            ListView_SetItemText(hList, row, 1, (LPWSTR)a.c_str());
            ListView_SetItemText(hList, row, 2, (LPWSTR)b.c_str());
            ListView_SetItemText(hList, row, 3, (LPWSTR)c.c_str());
            ListView_SetItemText(hList, row, 4, (LPWSTR)v.other.c_str());
        }
        row++;
    }
    if (row) ListView_EnsureVisible(hList, (top < row ? top : row - 1), FALSE);
    SendMessageW(hList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hList, nullptr, TRUE);
}

static void refresh(HWND w) {
    g_values.clear();
    SetWindowTextW(w, (L"Client Permissions - " + g_target.nick).c_str());
    status(g_names.empty() ? L"Yükleniyor..." : L"");
    fill();
    if (g_names.empty()) ts3.requestPermissionList(g_target.schid, nullptr);
    ts3.createReturnCode(g_pluginID, g_rcList, sizeof(g_rcList));
    ts3.requestPermissionOverview(g_target.schid, g_target.dbid, g_target.channel, g_rcList);
}

static unsigned selectedPerm() {
    int i = ListView_GetNextItem(hList, -1, LVNI_SELECTED);
    if (i < 0) return 0;
    LVITEMW item = {};
    item.mask = LVIF_PARAM;
    item.iItem = i;
    ListView_GetItem(hList, &item);
    return (unsigned)item.lParam;
}

static bool number(HWND h, int& out) {
    std::wstring s = text(h);
    wchar_t* end = nullptr;
    out = (int)wcstol(s.c_str(), &end, 10);
    return !s.empty() && end && !*end;
}

static void change(bool remove) {
    unsigned id = selectedPerm();
    if (!id) { status(L"Önce bir yetki seç."); return; }
    unsigned ids[2];
    int vals[2], skips[2], n = 0;
    if (remove) {
        auto it = g_values.find(id);
        if (it == g_values.end() || (!it->second.has && !it->second.hasGrant)) { status(L"Bu yetki gruptan/kanaldan geliyor, client yetkisi yok."); return; }
        if (it->second.has) ids[n++] = id;
        if (it->second.hasGrant) ids[n++] = id | 0x8000;
    } else {
        int x;
        if (number(hValue, x)) {
            ids[n] = id; vals[n] = x;
            skips[n] = SendMessageW(hSkip, BM_GETCHECK, 0, 0) == BST_CHECKED;
            n++;
        }
        if (number(hGrant, x)) { ids[n] = id | 0x8000; vals[n] = x; skips[n] = 0; n++; }
    }
    if (!n) { status(L"Geçerli bir sayı gir."); return; }
    ts3.createReturnCode(g_pluginID, g_rc, sizeof(g_rc));
    if (remove) ts3.requestClientDelPerm(g_target.schid, g_target.dbid, ids, n, g_rc);
    else ts3.requestClientAddPerm(g_target.schid, g_target.dbid, ids, vals, skips, n, g_rc);
    status(L"Gönderildi...");
}

static LRESULT CALLBACK listProc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (m == WM_NOTIFY && ((NMHDR*)lp)->code == NM_CUSTOMDRAW) {
        NMCUSTOMDRAW* cd = (NMCUSTOMDRAW*)lp;
        if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
            wchar_t b[64] = {};
            HDITEMW hi = {};
            hi.mask = HDI_TEXT; hi.pszText = b; hi.cchTextMax = 64;
            Header_GetItem(cd->hdr.hwndFrom, (int)cd->dwItemSpec, &hi);
            FillRect(cd->hdc, &cd->rc, g_field);
            RECT r = cd->rc; r.left += 6;
            SetBkMode(cd->hdc, TRANSPARENT);
            SetTextColor(cd->hdc, TXT);
            DrawTextW(cd->hdc, b, -1, &r, DT_SINGLELINE | DT_VCENTER);
            return CDRF_SKIPDEFAULT;
        }
    }
    return DefSubclassProc(h, m, wp, lp);
}

static HWND make(HWND p, const wchar_t* cls, const wchar_t* t, DWORD style, int id) {
    HWND h = CreateWindowExW(0, cls, t, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, p, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_font, TRUE);
    return h;
}

static void create(HWND w) {
    DWORD edit = WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL;
    DWORD check = BS_AUTOCHECKBOX | WS_TABSTOP;
    DWORD button = BS_OWNERDRAW | WS_TABSTOP;
    hSearch = make(w, L"EDIT", L"", edit, ID_SEARCH);
    SendMessageW(hSearch, EM_SETCUEBANNER, TRUE, (LPARAM)L"Yetki ara...");
    hOnly = make(w, L"BUTTON", L"Sadece verilenler", check, ID_ONLY);
    hList = make(w, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST);
    ListView_SetExtendedListViewStyle(hList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(hList, BG);
    ListView_SetTextBkColor(hList, BG);
    ListView_SetTextColor(hList, TXT);
    SetWindowTheme(hList, L"DarkMode_Explorer", nullptr);
    SetWindowSubclass(hList, listProc, 1, 0);
    const wchar_t* cols[] = { L"Permission", L"Value", L"Skip", L"Grant", L"Grup / Kanal" };
    for (int i = 0; i < 5; i++) {
        LVCOLUMNW c = {};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (LPWSTR)cols[i];
        c.cx = i == 0 ? 340 : i == 4 ? 260 : 60;
        ListView_InsertColumn(hList, i, &c);
    }
    hL1 = make(w, L"STATIC", L"Value", 0, 0);
    hValue = make(w, L"EDIT", L"", edit, ID_VALUE);
    hL2 = make(w, L"STATIC", L"Grant", 0, 0);
    hGrant = make(w, L"EDIT", L"", edit, ID_GRANT);
    hSkip = make(w, L"BUTTON", L"Skip", check, ID_SKIP);
    hApply = make(w, L"BUTTON", L"Uygula", button, ID_APPLY);
    hDel = make(w, L"BUTTON", L"Sil", button, ID_DEL);
    hRef = make(w, L"BUTTON", L"Yenile", button, ID_REFRESH);
    hStatus = make(w, L"STATIC", L"", 0, 0);
    SetWindowTheme(hOnly, L"", L"");
    SetWindowTheme(hSkip, L"", L"");
}

static void layout(int W, int H) {
    MoveWindow(hSearch, 10, 10, W - 180, 24, TRUE);
    MoveWindow(hOnly, W - 160, 10, 150, 24, TRUE);
    MoveWindow(hList, 10, 44, W - 20, H - 124, TRUE);
    int y = H - 70;
    MoveWindow(hL1, 10, y + 4, 40, 20, TRUE);
    MoveWindow(hValue, 52, y, 80, 24, TRUE);
    MoveWindow(hL2, 144, y + 4, 40, 20, TRUE);
    MoveWindow(hGrant, 186, y, 80, 24, TRUE);
    MoveWindow(hSkip, 280, y, 70, 24, TRUE);
    MoveWindow(hApply, W - 280, y, 85, 26, TRUE);
    MoveWindow(hDel, W - 188, y, 85, 26, TRUE);
    MoveWindow(hRef, W - 96, y, 85, 26, TRUE);
    MoveWindow(hStatus, 10, H - 30, W - 20, 20, TRUE);
}

static LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: create(w); return 0;
    case WM_SIZE: layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_TARGET: {
        Target* t = (Target*)lp;
        if (t->schid != g_target.schid) g_names.clear();
        g_target = *t; delete t;
        refresh(w);
        return 0;
    }
    case WM_NAME: {
        PermName* p = (PermName*)lp;
        if (!p->name.empty()) g_names[p->id] = p->name;
        delete p;
        return 0;
    }
    case WM_VAL: {
        PermVal* p = (PermVal*)lp;
        if (p->schid == g_target.schid && p->dbid == g_target.dbid) {
            Value& v = g_values[p->id & 0x7FFF];
            bool grant = (p->id & 0x8000) != 0;
            if (p->type == 1) {  // 1 = client yetkisi (düzenlenebilen)
                if (grant) { v.hasGrant = true; v.grant = p->value; }
                else { v.has = true; v.value = p->value; v.skip = p->skip; }
            } else if (!grant) {
                const wchar_t* src = p->type == 0 ? L"Server grubu" : p->type == 2 ? L"Kanal"
                    : p->type == 3 ? L"Kanal grubu" : L"Kanal client";
                std::wstring part = std::wstring(src) + L": " + std::to_wstring(p->value);
                if (v.other.find(part) == std::wstring::npos) v.other += (v.other.empty() ? L"" : L", ") + part;
            }
        }
        delete p;
        return 0;
    }
    case WM_NAMES_DONE: case WM_VALS_DONE: {
        fill();
        wchar_t b[96];
        swprintf(b, 96, L"%zu yetki, %zu tanesi bu kullanıcı için tanımlı", g_names.size(), g_values.size());
        status(b);
        return 0;
    }
    case WM_STATUS: {
        std::wstring* s = (std::wstring*)lp;
        if (s->empty()) refresh(w); else status(s->c_str());
        delete s;
        return 0;
    }
    case WM_COMMAND:
        if ((LOWORD(wp) == ID_SEARCH && HIWORD(wp) == EN_CHANGE) || LOWORD(wp) == ID_ONLY) fill();
        else if (LOWORD(wp) == ID_APPLY) change(false);
        else if (LOWORD(wp) == ID_DEL) {
            if (MessageBoxW(w, L"Seçili yetki silinsin mi?", L"Onay", MB_YESNO | MB_ICONQUESTION) == IDYES) change(true);
        }
        else if (LOWORD(wp) == ID_REFRESH) refresh(w);
        return 0;
    case WM_NOTIFY: {
        NMHDR* n = (NMHDR*)lp;
        if (n->idFrom != ID_LIST) break;
        if (n->code == LVN_ITEMCHANGED && (((NMLISTVIEW*)lp)->uNewState & LVIS_SELECTED)) {
            Value v;
            auto it = g_values.find(selectedPerm());
            if (it != g_values.end()) v = it->second;
            SetWindowTextW(hValue, v.has ? std::to_wstring(v.value).c_str() : L"1");
            SetWindowTextW(hGrant, v.hasGrant ? std::to_wstring(v.grant).c_str() : L"");
            SendMessageW(hSkip, BM_SETCHECK, v.skip ? BST_CHECKED : BST_UNCHECKED, 0);
        } else if (n->code == NM_DBLCLK) {
            SetFocus(hValue);
            SendMessageW(hValue, EM_SETSEL, 0, -1);
        }
        return 0;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT* d = (DRAWITEMSTRUCT*)lp;
        HBRUSH b = CreateSolidBrush((d->itemState & ODS_SELECTED) ? RGB(71, 82, 196) : RGB(78, 80, 88));
        FillRect(d->hDC, &d->rcItem, b);
        DeleteObject(b);
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, TXT);
        DrawTextW(d->hDC, text(d->hwndItem).c_str(), -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, TXT); SetBkColor((HDC)wp, FIELD);
        return (LRESULT)g_field;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN:
        SetTextColor((HDC)wp, TXT); SetBkColor((HDC)wp, BG);
        return (LRESULT)g_bg;
    case WM_DESTROY:
        g_wnd = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static DWORD WINAPI uiThread(LPVOID param) {
    INITCOMMONCONTROLSEX ic = { sizeof(ic), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&ic);
    g_bg = CreateSolidBrush(BG);
    g_field = CreateSolidBrush(FIELD);
    g_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    WNDCLASSW wc = {};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = g_inst;
    wc.hbrBackground = g_bg;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"TS3ClientPermsDark";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"Client Permissions", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 940, 620, nullptr, nullptr, g_inst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(w, 20, &dark, sizeof(dark));
    g_names.clear();
    g_target = Target();
    g_wnd = w;
    PostMessageW(w, WM_TARGET, 0, (LPARAM)param);
    ShowWindow(w, SW_SHOW);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    DeleteObject(g_bg); DeleteObject(g_field); DeleteObject(g_font);
    UnregisterClassW(L"TS3ClientPermsDark", g_inst);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) g_inst = h;
    return TRUE;
}

// ---- TS3 plugin arayüzü ----
EXPORT const char* ts3plugin_name() { return "Client Perms Dark"; }
EXPORT const char* ts3plugin_version() { return "1.0"; }
EXPORT int ts3plugin_apiVersion() { return 24; }
EXPORT const char* ts3plugin_author() { return "you"; }
EXPORT const char* ts3plugin_description() { return "Dark Client Permissions penceresi"; }
EXPORT void ts3plugin_setFunctionPointers(const struct TS3Functions funcs) { ts3 = funcs; }
EXPORT int ts3plugin_init() { return 0; }
EXPORT void ts3plugin_shutdown() {
    HWND w = g_wnd;
    if (w) PostMessageW(w, WM_CLOSE, 0, 0);
    if (g_thread) { WaitForSingleObject(g_thread, 3000); CloseHandle(g_thread); g_thread = nullptr; }
    free(g_pluginID);
    g_pluginID = nullptr;
}
EXPORT void ts3plugin_registerPluginID(const char* id) { g_pluginID = _strdup(id); }
EXPORT void ts3plugin_freeMemory(void* data) { free(data); }

EXPORT void ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon) {
    *menuItems = (PluginMenuItem**)calloc(2, sizeof(PluginMenuItem*));
    PluginMenuItem* item = (PluginMenuItem*)calloc(1, sizeof(PluginMenuItem));
    item->type = PLUGIN_MENU_TYPE_CLIENT;
    item->id = 1;
    strcpy_s(item->text, PLUGIN_MENU_BUFSZ, "Client Permissions (Dark)");
    (*menuItems)[0] = item;
    *menuIcon = (char*)calloc(PLUGIN_MENU_BUFSZ, 1);
}

EXPORT void ts3plugin_onMenuItemEvent(uint64 schid, enum PluginMenuType type, int menuItemID, uint64 selectedItemID) {
    if (type != PLUGIN_MENU_TYPE_CLIENT || menuItemID != 1) return;
    anyID client = (anyID)selectedItemID;
    uint64 dbid = 0;
    if (ts3.getClientVariableAsUInt64(schid, client, CLIENT_DATABASE_ID, &dbid) != ERROR_ok || !dbid) return;
    char* nick = nullptr;
    Target* t = new Target{ schid, dbid, L"" };
    if (ts3.getClientVariableAsString(schid, client, CLIENT_NICKNAME, &nick) == ERROR_ok) {
        t->nick = widen(nick);
        ts3.freeMemory(nick);
    }
    ts3.getChannelOfClient(schid, client, &t->channel);
    if (g_wnd) { post(WM_TARGET, t); SetForegroundWindow(g_wnd); return; }
    if (g_thread) { WaitForSingleObject(g_thread, 1000); CloseHandle(g_thread); }
    g_thread = CreateThread(nullptr, 0, uiThread, t, 0, nullptr);
}

EXPORT void ts3plugin_onPermissionListEvent(uint64, unsigned int id, const char* name, const char*) {
    if (g_wnd) post(WM_NAME, new PermName{ id, widen(name) });
}
EXPORT void ts3plugin_onPermissionListFinishedEvent(uint64) {
    if (g_wnd) PostMessageW(g_wnd, WM_NAMES_DONE, 0, 0);
}
EXPORT void ts3plugin_onPermissionOverviewEvent(uint64 schid, uint64 dbid, uint64, int type, uint64, uint64,
        unsigned int id, int value, int, int skip) {
    if (g_wnd) post(WM_VAL, new PermVal{ schid, dbid, id, value, skip, type });
}
EXPORT void ts3plugin_onPermissionOverviewFinishedEvent(uint64) {
    if (g_wnd) PostMessageW(g_wnd, WM_VALS_DONE, 0, 0);
}

static int result(const char* msg, unsigned error, const char* rc) {
    if (!g_wnd || !rc || !*rc) return 0;
    if (strcmp(rc, g_rcList) == 0) {  // liste isteği: sadece hatayı göster
        if (error != ERROR_ok && error != 0x0501 /* database empty result */)
            post(WM_STATUS, new std::wstring(L"Hata: " + widen(msg)));
        return 1;
    }
    if (strcmp(rc, g_rc) != 0) return 0;
    // boş metin = başarılı, listeyi yenile
    post(WM_STATUS, new std::wstring(error == ERROR_ok ? L"" : L"Hata: " + widen(msg)));
    return 1;
}
EXPORT int ts3plugin_onServerErrorEvent(uint64, const char* msg, unsigned int error, const char* rc, const char*) {
    return result(msg, error, rc);
}
EXPORT int ts3plugin_onServerPermissionErrorEvent(uint64, const char* msg, unsigned int error, const char* rc, unsigned int) {
    return result(msg, error, rc);
}
