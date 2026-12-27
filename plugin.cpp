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
#include <set>
#include <vector>
#include <tuple>
#include <commdlg.h>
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
#pragma comment(lib, "comdlg32.lib")

#define EXPORT extern "C" __declspec(dllexport)

static TS3Functions ts3;
static char* g_pluginID = nullptr;
static HINSTANCE g_inst;
static char g_rcList[128] = {};
static char g_rc[128] = {};  // son ekle/sil isteğinin return code'u
static HWND volatile g_wnd = nullptr;
static HANDLE g_thread = nullptr;

struct Target { uint64 schid, dbid; std::wstring nick, chName; uint64 channel = 0; };
struct PermName { unsigned id; std::wstring name, desc; };
struct PermVal { uint64 schid, dbid; int type; uint64 owner; unsigned id; int value, neg, skip; };
struct Group { bool channel; uint64 id; std::wstring name; };
struct Val { bool has = false, hasGrant = false; int value = 0, neg = 0, skip = 0, grant = 0; };
struct Row { std::wstring key, text, value, skip, neg, grant; unsigned perm = 0; int depth = 0; bool node = false, bold = false; };
typedef std::map<std::pair<std::wstring, unsigned>, Val> Perms;  // (yetki adı, id) -> değer, ada göre sıralı

enum { WM_TARGET = WM_APP + 1, WM_NAME, WM_GROUP, WM_VAL, WM_DONE, WM_STATUS };
enum { ID_FILTER = 100, ID_LIST, ID_VALUE, ID_GRANT, ID_SKIP, ID_APPLY, ID_DEL, ID_RELOAD, ID_EXPORT, ID_MODE, ID_CLOSE };

// Yalnızca pencere thread'i kullanır
static Target g_target;
static std::map<unsigned, PermName> g_names;
static std::map<uint64, std::wstring> g_sg, g_cg;
static std::map<std::tuple<int, uint64, unsigned>, Val> g_vals;  // (tür, sahip, yetki)
static std::vector<Row> g_rows;
static std::set<std::wstring> g_open = { L"sg", L"cl", L"ch" };
static HWND hTitle, hFL, hFilter, hList, hValue, hGrant, hSkip, hL1, hL2, hApply, hDel, hStatus, hReload, hExport, hMode, hClose;
static HBRUSH g_bg, g_field;
static HFONT g_font, g_bold;
static const COLORREF BG = RGB(30, 30, 30), FIELD = RGB(53, 53, 53), TXT = RGB(220, 220, 220);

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

static bool descriptions() { return SendMessageW(hMode, CB_GETCURSEL, 0, 0) == 1; }

static std::pair<std::wstring, unsigned> key(unsigned id) {
    auto it = g_names.find(id);
    if (it == g_names.end()) return { L"#" + std::to_wstring(id), id };
    return { descriptions() && !it->second.desc.empty() ? it->second.desc : it->second.name, id };
}

static Perms permsOf(int type, uint64 owner) {
    Perms p;
    for (auto& e : g_vals)
        if (std::get<0>(e.first) == type && std::get<1>(e.first) == owner) p[key(std::get<2>(e.first))] = e.second;
    return p;
}

static std::set<uint64> owners(int type) {
    std::set<uint64> o;
    for (auto& e : g_vals) if (std::get<0>(e.first) == type) o.insert(std::get<1>(e.first));
    return o;
}

// Sunucu gruplarının birleşimi: en yüksek değer; negated varsa en düşük negated
static Perms allGroups() {
    Perms out;
    for (uint64 g : owners(0))
        for (auto& p : permsOf(0, g)) {
            Val& a = out[p.first];
            const Val& b = p.second;
            if (b.has) {
                bool take = !a.has || (b.neg && !a.neg) || (b.neg == a.neg && (b.neg ? b.value < a.value : b.value > a.value));
                if (take) { a.value = b.value; a.neg = b.neg; a.has = true; }
                a.skip |= b.skip;
            }
            if (b.hasGrant && (!a.hasGrant || b.grant > a.grant)) { a.grant = b.grant; a.hasGrant = true; }
        }
    return out;
}

static Perms effective() {
    Perms out = allGroups();
    for (int type = 1; type <= 4; type++)  // client, kanal, kanal grubu, kanal client
        for (uint64 o : owners(type))
            for (auto& p : permsOf(type, o)) {
                Val& a = out[p.first];
                const Val& b = p.second;
                if (type > 1 && a.skip) continue;
                if (b.has) { a.value = b.value; a.neg = b.neg; a.skip |= b.skip; a.has = true; }
                if (b.hasGrant) { a.grant = b.grant; a.hasGrant = true; }
            }
    return out;
}

static bool addNode(const std::wstring& k, const std::wstring& label, int depth, bool children, bool bold = false) {
    bool open = children && (g_open.count(k) || !text(hFilter).empty());
    Row r;
    r.key = k; r.node = true; r.depth = depth; r.bold = bold;
    r.text = (!children ? L"   " : open ? L"⌄ " : L"› ") + label;
    g_rows.push_back(r);
    return open;
}

static void addPerms(const Perms& p, int depth) {
    std::wstring q = lower(text(hFilter));
    for (auto& e : p) {
        if (!q.empty() && lower(e.first.first).find(q) == std::wstring::npos) continue;
        const Val& v = e.second;
        Row r;
        r.perm = e.first.second; r.depth = depth; r.text = L"   " + e.first.first;
        if (v.has) {
            r.value = std::to_wstring(v.value);
            r.skip = v.skip ? L"✔" : L"";
            r.neg = v.neg ? L"✔" : L"";
        }
        if (v.hasGrant) r.grant = std::to_wstring(v.grant);
        g_rows.push_back(r);
    }
}

static void section(const std::wstring& k, const wchar_t* label, int type, std::map<uint64, std::wstring>* names, const std::wstring& single) {
    std::set<uint64> o = owners(type);
    if (!addNode(k, label, 0, !o.empty())) return;
    for (uint64 id : o) {
        std::wstring n = single;
        if (names) n = names->count(id) ? (*names)[id] : L"Grup " + std::to_wstring(id);
        std::wstring sub = k + L":" + std::to_wstring(id);
        if (addNode(sub, n, 1, true)) addPerms(permsOf(type, id), 2);
    }
    if (type == 0 && addNode(L"sg:all", L"All", 1, true, true)) addPerms(allGroups(), 2);
}

static void fill() {
    int top = ListView_GetTopIndex(hList);
    int page = ListView_GetCountPerPage(hList);
    g_rows.clear();
    section(L"sg", L"Server Groups", 0, &g_sg, L"");
    section(L"cl", L"Client", 1, nullptr, g_target.nick);
    section(L"ch", L"Channel", 2, nullptr, g_target.chName);
    section(L"cg", L"Channel Groups", 3, &g_cg, L"");
    section(L"cc", L"Channel Client", 4, nullptr, g_target.nick);
    if (addNode(L"all", L"All", 0, !g_vals.empty(), true)) addPerms(effective(), 1);
    // Yeni yetki eklemek için tüm liste
    if (addNode(L"add", L"Yetki ekle (tüm yetkiler)", 0, !g_names.empty())) {
        Perms p;
        for (auto& n : g_names) if (!(n.first & 0x8000)) p[key(n.first)] = Val();
        addPerms(p, 1);
    }
    SendMessageW(hList, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(hList);
    for (int i = 0; i < (int)g_rows.size(); i++) {
        Row& r = g_rows[i];
        std::wstring first = std::wstring(r.depth * 5, L' ') + r.text;
        LVITEMW item = {};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = (LPWSTR)first.c_str();
        ListView_InsertItem(hList, &item);
        ListView_SetItemText(hList, i, 1, (LPWSTR)r.value.c_str());
        ListView_SetItemText(hList, i, 2, (LPWSTR)r.skip.c_str());
        ListView_SetItemText(hList, i, 3, (LPWSTR)r.neg.c_str());
        ListView_SetItemText(hList, i, 4, (LPWSTR)r.grant.c_str());
    }
    int last = (int)g_rows.size() - 1;
    if (top > 0) ListView_EnsureVisible(hList, top + page - 1 < last ? top + page - 1 : last, FALSE);
    SendMessageW(hList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hList, nullptr, TRUE);
}

static void reload() {
    g_vals.clear();
    SetWindowTextW(hTitle, (g_target.nick + L" in channel \"" + g_target.chName + L"\"").c_str());
    status(L"");
    fill();
    if (g_names.empty()) ts3.requestPermissionList(g_target.schid, nullptr);
    ts3.requestServerGroupList(g_target.schid, nullptr);
    ts3.requestChannelGroupList(g_target.schid, nullptr);
    ts3.createReturnCode(g_pluginID, g_rcList, sizeof(g_rcList));
    ts3.requestPermissionOverview(g_target.schid, g_target.dbid, g_target.channel, g_rcList);
}

static unsigned selectedPerm() {
    int i = ListView_GetNextItem(hList, -1, LVNI_SELECTED);
    return i >= 0 && i < (int)g_rows.size() ? g_rows[i].perm : 0;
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
    int vals[2], skips[2], n = 0, x;
    if (remove) {
        auto it = g_vals.find(std::make_tuple(1, g_target.dbid, id));
        if (it == g_vals.end()) { status(L"Bu kullanıcıda böyle bir client yetkisi yok."); return; }
        if (it->second.has) ids[n++] = id;
        if (it->second.hasGrant) ids[n++] = id | 0x8000;
    } else {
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
}

static void exportText(HWND w) {
    wchar_t path[MAX_PATH] = L"permissions.txt";
    OPENFILENAMEW o = { sizeof(o) };
    o.hwndOwner = w; o.lpstrFile = path; o.nMaxFile = MAX_PATH;
    o.lpstrFilter = L"Text\0*.txt\0"; o.lpstrDefExt = L"txt";
    o.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&o)) return;
    std::wstring out = text(hTitle) + L"\r\nPermission\tValue\tSkip\tNegated\tGrant\r\n";
    for (auto& r : g_rows)
        out += std::wstring(r.depth * 2, L' ') + r.text + L"\t" + r.value + L"\t" + r.skip + L"\t" + r.neg + L"\t" + r.grant + L"\r\n";
    int n = WideCharToMultiByte(CP_UTF8, 0, out.c_str(), (int)out.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, out.c_str(), (int)out.size(), &u[0], n, nullptr, nullptr);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"wb") || !f) { status(L"Dosya yazılamadı."); return; }
    fwrite(u.data(), 1, u.size(), f);
    fclose(f);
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
    DWORD edit = WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, button = BS_OWNERDRAW | WS_TABSTOP;
    hTitle = make(w, L"STATIC", L"", SS_CENTER | SS_NOPREFIX, 0);
    hFL = make(w, L"STATIC", L"Filter:", 0, 0);
    hFilter = make(w, L"EDIT", L"", edit, ID_FILTER);
    hList = make(w, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP, ID_LIST);
    ListView_SetExtendedListViewStyle(hList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(hList, BG);
    ListView_SetTextBkColor(hList, BG);
    ListView_SetTextColor(hList, TXT);
    SetWindowTheme(hList, L"DarkMode_Explorer", nullptr);
    SetWindowSubclass(hList, listProc, 1, 0);
    const wchar_t* cols[] = { L"Permission", L"Value", L"Skip", L"Negated", L"Grant" };
    for (int i = 0; i < 5; i++) {
        LVCOLUMNW c = {};
        c.mask = LVCF_TEXT | LVCF_WIDTH;
        c.pszText = (LPWSTR)cols[i];
        c.cx = i ? 65 : 325;
        ListView_InsertColumn(hList, i, &c);
    }
    hL1 = make(w, L"STATIC", L"Value", 0, 0);
    hValue = make(w, L"EDIT", L"", edit, ID_VALUE);
    hL2 = make(w, L"STATIC", L"Grant", 0, 0);
    hGrant = make(w, L"EDIT", L"", edit, ID_GRANT);
    hSkip = make(w, L"BUTTON", L"Skip", BS_AUTOCHECKBOX | WS_TABSTOP, ID_SKIP);
    SetWindowTheme(hSkip, L"", L"");
    hApply = make(w, L"BUTTON", L"Uygula", button, ID_APPLY);
    hDel = make(w, L"BUTTON", L"Sil", button, ID_DEL);
    hStatus = make(w, L"STATIC", L"", SS_NOPREFIX, 0);
    hReload = make(w, L"BUTTON", L"Reload", button, ID_RELOAD);
    hExport = make(w, L"BUTTON", L"Export as Text", button, ID_EXPORT);
    hMode = make(w, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, ID_MODE);
    SendMessageW(hMode, CB_ADDSTRING, 0, (LPARAM)L"Show names");
    SendMessageW(hMode, CB_ADDSTRING, 0, (LPARAM)L"Show descriptions");
    SendMessageW(hMode, CB_SETCURSEL, 0, 0);
    SetWindowTheme(hMode, L"DarkMode_CFD", nullptr);
    hClose = make(w, L"BUTTON", L"Close", button, ID_CLOSE);
}

static void layout(int W, int H) {
    auto move = [](HWND h, int x, int y, int cx, int cy) { MoveWindow(h, x, y, cx, cy, TRUE); };
    move(hTitle, 8, 14, W - 236, 20);
    move(hFL, W - 205, 16, 40, 20);
    move(hFilter, W - 160, 12, 152, 26);
    move(hList, 8, 46, W - 16, H - 148);
    int y = H - 94;
    move(hL1, 8, y + 4, 38, 20); move(hValue, 48, y, 65, 24);
    move(hL2, 122, y + 4, 38, 20); move(hGrant, 162, y, 65, 24);
    move(hSkip, 238, y, 55, 24);
    move(hApply, 300, y, 75, 25); move(hDel, 382, y, 60, 25);
    move(hStatus, 450, y + 4, W - 458, 20);
    y = H - 36;
    move(hReload, 8, y, 83, 26); move(hExport, 97, y, 124, 26);
    move(hMode, W / 2, y, 140, 100);
    move(hClose, W - 82, y, 74, 26);
}

static LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: create(w); return 0;
    case WM_SIZE: layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_TARGET: {
        Target* t = (Target*)lp;
        if (t->schid != g_target.schid) { g_names.clear(); g_sg.clear(); g_cg.clear(); }
        g_target = *t; delete t;
        reload();
        return 0;
    }
    case WM_NAME: {
        PermName* p = (PermName*)lp;
        if (!p->name.empty()) g_names[p->id] = *p;
        delete p;
        return 0;
    }
    case WM_GROUP: {
        Group* g = (Group*)lp;
        (g->channel ? g_cg : g_sg)[g->id] = g->name;
        delete g;
        return 0;
    }
    case WM_VAL: {
        PermVal* p = (PermVal*)lp;
        if (p->schid == g_target.schid && p->dbid == g_target.dbid) {
            Val& v = g_vals[std::make_tuple(p->type, p->owner, p->id & 0x7FFF)];
            if (p->id & 0x8000) { v.hasGrant = true; v.grant = p->value; }
            else { v.has = true; v.value = p->value; v.neg = p->neg; v.skip = p->skip; }
        }
        delete p;
        return 0;
    }
    case WM_DONE: fill(); return 0;
    case WM_STATUS: {
        std::wstring* s = (std::wstring*)lp;
        if (s->empty()) reload(); else status(s->c_str());
        delete s;
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_FILTER: if (HIWORD(wp) == EN_CHANGE) fill(); break;
        case ID_MODE: if (HIWORD(wp) == CBN_SELCHANGE) fill(); break;
        case ID_APPLY: change(false); break;
        case ID_DEL:
            if (MessageBoxW(w, L"Seçili client yetkisi silinsin mi?", L"Onay", MB_YESNO | MB_ICONQUESTION) == IDYES) change(true);
            break;
        case ID_RELOAD: reload(); break;
        case ID_EXPORT: exportText(w); break;
        case ID_CLOSE: case IDCANCEL: DestroyWindow(w); break;
        }
        return 0;
    case WM_NOTIFY: {
        NMHDR* n = (NMHDR*)lp;
        if (n->idFrom != ID_LIST) break;
        if (n->code == NM_CUSTOMDRAW) {
            NMLVCUSTOMDRAW* cd = (NMLVCUSTOMDRAW*)lp;
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                size_t i = cd->nmcd.dwItemSpec;
                SelectObject(cd->nmcd.hdc, i < g_rows.size() && g_rows[i].bold ? g_bold : g_font);
                return CDRF_NEWFONT;
            }
            return CDRF_DODEFAULT;
        }
        if (n->code == NM_CLICK) {
            int i = ((NMITEMACTIVATE*)lp)->iItem;
            if (i >= 0 && i < (int)g_rows.size() && g_rows[i].node) {
                std::wstring k = g_rows[i].key;
                if (!g_open.erase(k)) g_open.insert(k);
                fill();
            }
        } else if (n->code == LVN_ITEMCHANGED && (((NMLISTVIEW*)lp)->uNewState & LVIS_SELECTED)) {
            unsigned id = selectedPerm();
            if (!id) return 0;
            Val v;
            auto it = g_vals.find(std::make_tuple(1, g_target.dbid, id));
            if (it != g_vals.end()) v = it->second;
            SetWindowTextW(hValue, v.has ? std::to_wstring(v.value).c_str() : L"1");
            SetWindowTextW(hGrant, v.hasGrant ? std::to_wstring(v.grant).c_str() : L"");
            SendMessageW(hSkip, BM_SETCHECK, v.skip ? BST_CHECKED : BST_UNCHECKED, 0);
        }
        return 0;
    }
    case WM_DRAWITEM: {
        DRAWITEMSTRUCT* d = (DRAWITEMSTRUCT*)lp;
        HBRUSH b = CreateSolidBrush((d->itemState & ODS_SELECTED) ? RGB(90, 90, 90) : RGB(60, 60, 60));
        FillRect(d->hDC, &d->rcItem, b);
        DeleteObject(b);
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, TXT);
        DrawTextW(d->hDC, text(d->hwndItem).c_str(), -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return TRUE;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX:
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
    g_bold = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    WNDCLASSW wc = {};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = g_inst;
    wc.hbrBackground = g_bg;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"TS3ClientPermsDark";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"Permissions Overview", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 660, 560, nullptr, nullptr, g_inst, nullptr);
    g_names.clear(); g_sg.clear(); g_cg.clear();
    g_target = Target();
    g_wnd = w;
    PostMessageW(w, WM_TARGET, 0, (LPARAM)param);
    ShowWindow(w, SW_SHOW);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(w, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    DeleteObject(g_bg); DeleteObject(g_field); DeleteObject(g_font); DeleteObject(g_bold);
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
    strcpy_s(item->text, PLUGIN_MENU_BUFSZ, "Permissions Overview (Edit)");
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
    char* ch = nullptr;
    if (ts3.getChannelOfClient(schid, client, &t->channel) == ERROR_ok &&
        ts3.getChannelVariableAsString(schid, t->channel, CHANNEL_NAME, &ch) == ERROR_ok) {
        t->chName = widen(ch);
        ts3.freeMemory(ch);
    }
    if (g_wnd) { post(WM_TARGET, t); SetForegroundWindow(g_wnd); return; }
    if (g_thread) { WaitForSingleObject(g_thread, 1000); CloseHandle(g_thread); }
    g_thread = CreateThread(nullptr, 0, uiThread, t, 0, nullptr);
}

EXPORT void ts3plugin_onPermissionListEvent(uint64, unsigned int id, const char* name, const char* desc) {
    if (g_wnd) post(WM_NAME, new PermName{ id, widen(name), widen(desc) });
}
EXPORT void ts3plugin_onPermissionListFinishedEvent(uint64) {
    if (g_wnd) PostMessageW(g_wnd, WM_DONE, 0, 0);
}
EXPORT void ts3plugin_onServerGroupListEvent(uint64, uint64 id, const char* name, int, int, int) {
    if (g_wnd) post(WM_GROUP, new Group{ false, id, widen(name) });
}
EXPORT void ts3plugin_onServerGroupListFinishedEvent(uint64) {
    if (g_wnd) PostMessageW(g_wnd, WM_DONE, 0, 0);
}
EXPORT void ts3plugin_onChannelGroupListEvent(uint64, uint64 id, const char* name, int, int, int) {
    if (g_wnd) post(WM_GROUP, new Group{ true, id, widen(name) });
}
EXPORT void ts3plugin_onChannelGroupListFinishedEvent(uint64) {
    if (g_wnd) PostMessageW(g_wnd, WM_DONE, 0, 0);
}
EXPORT void ts3plugin_onPermissionOverviewEvent(uint64 schid, uint64 dbid, uint64, int type, uint64 id1, uint64 id2,
        unsigned int id, int value, int neg, int skip) {
    // kanal grubunda grup id'si id2'de
    if (g_wnd) post(WM_VAL, new PermVal{ schid, dbid, type, type == 3 ? id2 : id1, id, value, neg, skip });
}
EXPORT void ts3plugin_onPermissionOverviewFinishedEvent(uint64) {
    if (g_wnd) PostMessageW(g_wnd, WM_DONE, 0, 0);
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
