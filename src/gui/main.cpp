// Tavrynexo Repair Studio - native Win32 user interface (no third-party dependencies)
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <functional>
#include <iterator>
#include <thread>

#include "../core/i18n.h"
#include "../core/leftovers.h"
#include "../core/platform.h"
#include "../core/repair.h"
#include "resource.h"

#ifdef _MSC_VER
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "uuid.lib")
#endif

using namespace trs;

namespace {

const wchar_t* kAppVersion = L"1.0.0";
const wchar_t* kClassName = L"TavrynexoRepairStudioMainWindow";

enum { ID_TOOLBAR = 5001, ID_TAB = 5002, ID_LV_REPAIR = 5003, ID_LV_LEFT = 5004, ID_LV_QUAR = 5005, ID_REPORT = 5006, ID_STATUS = 5007, ID_PROGRESS = 5008 };
enum { WM_APP_CALL = WM_APP + 1 };

// ---------------------------------------------------------------- helpers
std::wstring W(const std::string& u8) {
    if (u8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], n);
    return w;
}
std::string U(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
std::wstring NormalizeNewlines(const std::wstring& in) {
    std::wstring out;
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == L'\n' && (i == 0 || in[i - 1] != L'\r')) out += L"\r\n";
        else out += in[i];
    }
    return out;
}

struct FileItem {
    fs::path path;
    FileKind kind = FileKind::Unknown;
    uint64_t size = 0;
    bool done = false;
    Report report;
    std::wstring statusText;
};

const char* StatusId(RepairStatus s) {
    switch (s) {
        case RepairStatus::Healthy: return "st.healthy";
        case RepairStatus::NeedsRepair: return "st.needs_repair";
        case RepairStatus::Repaired: return "st.repaired";
        case RepairStatus::Partial: return "st.partial";
        case RepairStatus::Damaged: return "st.damaged";
        case RepairStatus::Unsupported: return "st.unsupported";
        default: return "st.failed";
    }
}

struct App {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr, hTool = nullptr, hTab = nullptr, hLvRepair = nullptr, hLvLeft = nullptr, hLvQuar = nullptr,
         hReport = nullptr, hStatus = nullptr, hProgress = nullptr;
    HFONT font = nullptr;
    HIMAGELIST himl = nullptr;
    HACCEL accel = nullptr;
    int dpi = 96;
    Lang lang = Lang::En;
    bool simulation = true;
    bool dropDamaged = false;
    fs::path outDir;       // empty = next to the original
    fs::path rulesPath;
    RuleSet rules;
    bool rulesOk = false;
    std::string rulesError;
    std::vector<FileItem> files;
    std::vector<Finding> findings;
    std::vector<QItem> qitems;
    fs::path lastOutput;
    std::wstring logText;
    std::atomic<bool> cancel{false};
    std::atomic<bool> busy{false};
    std::thread worker;
    int curTab = 0;

    int S(int v) const { return MulDiv(v, dpi, 96); }
    std::wstring T(const char* id) const { return W(Tr(lang, id)); }
    std::wstring TF(const char* id, const std::vector<std::string>& a) const { return W(TrFormat(lang, id, a)); }
    fs::path quarantineDir() const { return platform::AppDataDir() / "Quarantine"; }
    fs::path settingsFile() const { return platform::AppDataDir() / "settings.ini"; }
} g;

// run a function on the UI thread (safe to call from the worker)
void PostUi(std::function<void()> fn) {
    if (!g.hwnd) return;
    auto* p = new std::function<void()>(std::move(fn));
    if (!PostMessageW(g.hwnd, WM_APP_CALL, 0, (LPARAM)p)) delete p;
}

// ---------------------------------------------------------------- settings
void LoadSettings() {
    fs::path f = g.settingsFile();
    wchar_t buf[2048];
    GetPrivateProfileStringW(L"app", L"lang", L"", buf, 64, f.c_str());
    if (buf[0]) g.lang = ParseLang(U(buf));
    else {
        wchar_t loc[LOCALE_NAME_MAX_LENGTH] = L"en";
        GetUserDefaultLocaleName(loc, LOCALE_NAME_MAX_LENGTH);
        g.lang = ParseLang(U(loc));
    }
    g.simulation = GetPrivateProfileIntW(L"app", L"simulation", 1, f.c_str()) != 0;
    g.dropDamaged = GetPrivateProfileIntW(L"app", L"dropdamaged", 0, f.c_str()) != 0;
    GetPrivateProfileStringW(L"app", L"outdir", L"", buf, 2048, f.c_str());
    g.outDir = buf;
}
void SaveSettings() {
    fs::path f = g.settingsFile();
    std::error_code ec;
    fs::create_directories(f.parent_path(), ec);
    if (!fs::exists(f, ec)) {   // create as UTF-16 so that non-ASCII folder names survive
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) { const unsigned char bom[2] = {0xFF, 0xFE}; DWORD w; WriteFile(h, bom, 2, &w, nullptr); CloseHandle(h); }
    }
    WritePrivateProfileStringW(L"app", L"lang", W(LangCode(g.lang)).c_str(), f.c_str());
    WritePrivateProfileStringW(L"app", L"simulation", g.simulation ? L"1" : L"0", f.c_str());
    WritePrivateProfileStringW(L"app", L"dropdamaged", g.dropDamaged ? L"1" : L"0", f.c_str());
    WritePrivateProfileStringW(L"app", L"outdir", g.outDir.c_str(), f.c_str());
}

// ---------------------------------------------------------------- rules
fs::path ExeDir() {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof buf / sizeof buf[0]));
    return fs::path(std::wstring(buf, n)).parent_path();
}
void LoadRulesFile() {
    g.rulesPath = ExeDir() / "rules" / "leftovers.json";
    g.rulesOk = LoadRules(g.rulesPath, g.rules, &g.rulesError);
}

// ---------------------------------------------------------------- UI creation
void Layout();
void ShowTab(int idx);
void RefreshRepairList();
void RefreshLeftList();
void RefreshQuarList();
void UpdateToolbarState();

HIMAGELIST BuildImageList() {
    int sz = g.S(32);
    if (sz < 32) sz = 32;
    HIMAGELIST il = ImageList_Create(sz, sz, ILC_COLOR32 | ILC_MASK, 9, 1);
    const int ids[] = {IDI_TB_ADD, IDI_TB_ANALYZE, IDI_TB_REPAIR, IDI_TB_SCAN, IDI_TB_QUAR, IDI_TB_RESTORE, IDI_TB_STOP, IDI_TB_REPORT, IDI_TB_ABOUT};
    for (int id : ids) {
        HICON ic = (HICON)LoadImageW(g.hInst, MAKEINTRESOURCEW(id), IMAGE_ICON, sz, sz, LR_DEFAULTCOLOR);
        if (ic) { ImageList_AddIcon(il, ic); DestroyIcon(ic); }
    }
    return il;
}

void CreateFontForDpi() {
    if (g.font) DeleteObject(g.font);
    NONCLIENTMETRICSW ncm = {sizeof ncm};
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, g.dpi)) g.font = CreateFontIndirectW(&ncm.lfMessageFont);
    else g.font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
}

void SetFontAll(HWND h) { if (h) SendMessageW(h, WM_SETFONT, (WPARAM)g.font, TRUE); }

void AddColumn(HWND lv, int idx, const std::wstring& text, int width, int fmt = LVCFMT_LEFT) {
    LVCOLUMNW c = {};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    c.pszText = const_cast<wchar_t*>(text.c_str());
    c.cx = width;
    c.fmt = fmt;
    SendMessageW(lv, LVM_INSERTCOLUMNW, idx, (LPARAM)&c);
}

HWND MakeList(int id, DWORD exStyle, bool checks) {
    HWND h = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_TABSTOP | WS_CLIPSIBLINGS | LVS_REPORT | LVS_SHOWSELALWAYS,
                             0, 0, 0, 0, g.hwnd, (HMENU)(INT_PTR)id, g.hInst, nullptr);
    DWORD ex = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | exStyle;
    if (checks) ex |= LVS_EX_CHECKBOXES;
    SendMessageW(h, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, ex);
    SetWindowTheme(h, L"Explorer", nullptr);
    SetFontAll(h);
    return h;
}

void DestroyControls() {
    for (HWND* h : {&g.hProgress, &g.hStatus, &g.hReport, &g.hLvQuar, &g.hLvLeft, &g.hLvRepair, &g.hTab, &g.hTool}) {
        if (*h) { DestroyWindow(*h); *h = nullptr; }
    }
    if (g.himl) { ImageList_Destroy(g.himl); g.himl = nullptr; }
}

void BuildMenu() {
    HMENU bar = CreateMenu();
    auto add = [&](HMENU m, UINT id, const char* key, bool checked = false) {
        AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), id, g.T(key).c_str());
    };
    HMENU file = CreatePopupMenu();
    add(file, IDM_ADD, "m.add_files");
    add(file, IDM_CLEAR, "m.clear_list");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    add(file, IDM_OPENOUT, "m.open_output");
    add(file, IDM_SAVEREPORT, "m.save_report");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    add(file, IDM_EXIT, "m.exit");

    HMENU cmd = CreatePopupMenu();
    add(cmd, IDM_ANALYZE, "m.analyze");
    add(cmd, IDM_REPAIR, "m.repair");
    AppendMenuW(cmd, MF_SEPARATOR, 0, nullptr);
    add(cmd, IDM_SCAN, "m.scan");
    add(cmd, IDM_QUARANTINE, "m.quarantine");
    add(cmd, IDM_RESTORE, "m.restore");
    add(cmd, IDM_PURGE, "m.purge");
    AppendMenuW(cmd, MF_SEPARATOR, 0, nullptr);
    add(cmd, IDM_SELALL, "m.select_all");
    add(cmd, IDM_STOP, "m.stop");

    HMENU tools = CreatePopupMenu();
    add(tools, IDM_RULESINFO, "m.rules_info");
    add(tools, IDM_OPENQ, "m.open_quarantine");

    HMENU lang = CreatePopupMenu();
    AppendMenuW(lang, MF_STRING | (g.lang == Lang::En ? MF_CHECKED : 0), IDM_LANG_EN, L"English");
    AppendMenuW(lang, MF_STRING | (g.lang == Lang::Ar ? MF_CHECKED : 0), IDM_LANG_AR, L"\u0627\u0644\u0639\u0631\u0628\u064A\u0629");
    AppendMenuW(lang, MF_STRING | (g.lang == Lang::Es ? MF_CHECKED : 0), IDM_LANG_ES, L"Espa\u00F1ol");
    AppendMenuW(lang, MF_STRING | (g.lang == Lang::Ja ? MF_CHECKED : 0), IDM_LANG_JA, L"\u65E5\u672C\u8A9E");

    HMENU opts = CreatePopupMenu();
    AppendMenuW(opts, MF_POPUP, (UINT_PTR)lang, g.T("m.language").c_str());
    AppendMenuW(opts, MF_SEPARATOR, 0, nullptr);
    add(opts, IDM_SIMULATION, "m.simulation", g.simulation);
    add(opts, IDM_OUT_NEXT, "m.out_next", g.outDir.empty());
    add(opts, IDM_OUT_CHOOSE, "m.out_choose", !g.outDir.empty());
    add(opts, IDM_DROPDAMAGED, "m.drop_damaged", g.dropDamaged);

    HMENU help = CreatePopupMenu();
    add(help, IDM_ABOUT, "m.about");

    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, g.T("menu.file").c_str());
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)cmd, g.T("menu.commands").c_str());
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)tools, g.T("menu.tools").c_str());
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)opts, g.T("menu.options").c_str());
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, g.T("menu.help").c_str());

    if (IsRtl(g.lang)) {   // right-to-left drop-down menus
        for (HMENU m : {file, cmd, tools, opts, help, lang}) {
            int n = GetMenuItemCount(m);
            for (int i = 0; i < n; i++) {
                MENUITEMINFOW mi = {sizeof mi};
                mi.fMask = MIIM_FTYPE;
                if (GetMenuItemInfoW(m, i, TRUE, &mi) && !(mi.fType & MFT_SEPARATOR)) {
                    mi.fType |= MFT_RIGHTORDER;
                    SetMenuItemInfoW(m, i, TRUE, &mi);
                }
            }
        }
    }
    HMENU old = GetMenu(g.hwnd);
    SetMenu(g.hwnd, bar);
    if (old) DestroyMenu(old);
}

void BuildToolbar() {
    g.himl = BuildImageList();
    g.hTool = CreateWindowExW(0, TOOLBARCLASSNAMEW, nullptr,
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TBSTYLE_FLAT | CCS_NODIVIDER | CCS_NOPARENTALIGN | CCS_NORESIZE,
                              0, 0, 0, 0, g.hwnd, (HMENU)(INT_PTR)ID_TOOLBAR, g.hInst, nullptr);
    SendMessageW(g.hTool, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(g.hTool, TB_SETIMAGELIST, 0, (LPARAM)g.himl);
    SendMessageW(g.hTool, TB_SETMAXTEXTROWS, 1, 0);
    SetFontAll(g.hTool);
    struct B { int img; int cmd; const char* key; };
    const B bs[] = {{0, IDM_ADD, "tb.add"}, {-1, 0, nullptr}, {1, IDM_ANALYZE, "tb.analyze"}, {2, IDM_REPAIR, "tb.repair"}, {-1, 0, nullptr},
                    {3, IDM_SCAN, "tb.scan"}, {4, IDM_QUARANTINE, "tb.quarantine"}, {5, IDM_RESTORE, "tb.restore"}, {-1, 0, nullptr},
                    {6, IDM_STOP, "tb.stop"}, {-1, 0, nullptr}, {7, IDM_SAVEREPORT, "tb.report"}, {8, IDM_ABOUT, "tb.about"}};
    static std::vector<std::wstring> labels;   // must outlive the buttons only until TB_ADDBUTTONS copies them
    labels.clear();
    for (const B& b : bs) labels.push_back(b.key ? g.T(b.key) : L"");
    for (size_t i = 0; i < std::size(bs); i++) {
        TBBUTTON tb = {};
        if (bs[i].img < 0) { tb.fsStyle = BTNS_SEP; tb.iBitmap = g.S(10); }
        else {
            tb.iBitmap = bs[i].img;
            tb.idCommand = bs[i].cmd;
            tb.fsState = TBSTATE_ENABLED;
            tb.fsStyle = BTNS_BUTTON | BTNS_AUTOSIZE | BTNS_SHOWTEXT;
            tb.iString = (INT_PTR)labels[i].c_str();
        }
        SendMessageW(g.hTool, TB_ADDBUTTONSW, 1, (LPARAM)&tb);
    }
    SendMessageW(g.hTool, TB_AUTOSIZE, 0, 0);
}

void BuildUi() {
    DestroyControls();
    DWORD ex = GetWindowLongW(g.hwnd, GWL_EXSTYLE);
    ex = IsRtl(g.lang) ? (ex | WS_EX_LAYOUTRTL) : (ex & ~(DWORD)WS_EX_LAYOUTRTL);
    SetWindowLongW(g.hwnd, GWL_EXSTYLE, ex);
    SetWindowPos(g.hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    CreateFontForDpi();
    BuildMenu();
    BuildToolbar();

    g.hTab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 0, 0, g.hwnd, (HMENU)(INT_PTR)ID_TAB, g.hInst, nullptr);
    SetFontAll(g.hTab);
    const char* tabs[] = {"tab.repair", "tab.leftovers", "tab.quarantine"};
    for (int i = 0; i < 3; i++) {
        std::wstring t = g.T(tabs[i]);
        TCITEMW ti = {};
        ti.mask = TCIF_TEXT;
        ti.pszText = const_cast<wchar_t*>(t.c_str());
        SendMessageW(g.hTab, TCM_INSERTITEMW, i, (LPARAM)&ti);
    }

    g.hLvRepair = MakeList(ID_LV_REPAIR, 0, false);
    AddColumn(g.hLvRepair, 0, g.T("col.name"), g.S(260));
    AddColumn(g.hLvRepair, 1, g.T("col.type"), g.S(60));
    AddColumn(g.hLvRepair, 2, g.T("col.size"), g.S(90), LVCFMT_RIGHT);
    AddColumn(g.hLvRepair, 3, g.T("col.status"), g.S(140));
    AddColumn(g.hLvRepair, 4, g.T("col.details"), g.S(360));

    g.hLvLeft = MakeList(ID_LV_LEFT, 0, true);
    AddColumn(g.hLvLeft, 0, g.T("col.program"), g.S(230));
    AddColumn(g.hLvLeft, 1, g.T("col.category"), g.S(140));
    AddColumn(g.hLvLeft, 2, g.T("col.risk"), g.S(80));
    AddColumn(g.hLvLeft, 3, g.T("col.size"), g.S(90), LVCFMT_RIGHT);
    AddColumn(g.hLvLeft, 4, g.T("col.status"), g.S(170));
    AddColumn(g.hLvLeft, 5, g.T("col.path"), g.S(420));

    g.hLvQuar = MakeList(ID_LV_QUAR, 0, true);
    AddColumn(g.hLvQuar, 0, g.T("col.original"), g.S(420));
    AddColumn(g.hLvQuar, 1, g.T("col.size"), g.S(90), LVCFMT_RIGHT);
    AddColumn(g.hLvQuar, 2, g.T("col.date"), g.S(160));
    AddColumn(g.hLvQuar, 3, g.T("col.program"), g.S(160));

    g.hReport = CreateWindowExW(WS_EX_CLIENTEDGE | (IsRtl(g.lang) ? WS_EX_RTLREADING : 0), L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPSIBLINGS | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                0, 0, 0, 0, g.hwnd, (HMENU)(INT_PTR)ID_REPORT, g.hInst, nullptr);
    SetFontAll(g.hReport);

    g.hStatus = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0, g.hwnd, (HMENU)(INT_PTR)ID_STATUS, g.hInst, nullptr);
    SetFontAll(g.hStatus);
    g.hProgress = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | PBS_SMOOTH, 0, 0, 0, 0, g.hStatus, (HMENU)(INT_PTR)ID_PROGRESS, g.hInst, nullptr);
    SendMessageW(g.hProgress, PBM_SETRANGE32, 0, 1000);

    SendMessageW(g.hStatus, SB_SETTEXTW, 0, (LPARAM)g.T("sb.ready").c_str());
    SendMessageW(g.hTab, TCM_SETCURSEL, g.curTab, 0);
    RefreshRepairList();
    RefreshLeftList();
    RefreshQuarList();
    ShowTab(g.curTab);
    UpdateToolbarState();
    Layout();
    SetWindowTextW(g.hwnd, g.T("app.title").c_str());
    SetWindowTextW(g.hReport, NormalizeNewlines(g.logText.empty() ? g.T("rep.hint_select") : g.logText).c_str());
}

void Layout() {
    if (!g.hwnd || !g.hTool) return;
    RECT rc;
    GetClientRect(g.hwnd, &rc);
    int w = rc.right, h = rc.bottom;
    SendMessageW(g.hTool, TB_AUTOSIZE, 0, 0);
    RECT tr;
    GetWindowRect(g.hTool, &tr);
    int tbH = tr.bottom - tr.top;
    SetWindowPos(g.hTool, nullptr, 0, 0, w, tbH, SWP_NOZORDER);
    SendMessageW(g.hStatus, WM_SIZE, 0, 0);
    RECT sr;
    GetWindowRect(g.hStatus, &sr);
    int sbH = sr.bottom - sr.top;
    int area = h - tbH - sbH;
    if (area < 50) area = 50;
    int reportH = std::max(g.S(110), area * 28 / 100);
    int tabH = area - reportH - g.S(4);
    SetWindowPos(g.hTab, nullptr, 0, tbH, w, tabH, SWP_NOZORDER);
    RECT disp = {0, 0, w, tabH};
    SendMessageW(g.hTab, TCM_ADJUSTRECT, FALSE, (LPARAM)&disp);
    for (HWND lv : {g.hLvRepair, g.hLvLeft, g.hLvQuar})
        SetWindowPos(lv, nullptr, disp.left, tbH + disp.top, disp.right - disp.left, disp.bottom - disp.top, SWP_NOZORDER);
    SetWindowPos(g.hReport, nullptr, 0, tbH + tabH + g.S(4), w, reportH, SWP_NOZORDER);
    // status bar parts: text | progress | info
    int pw = g.S(200), iw = g.S(190);
    int parts[3] = {std::max(g.S(100), w - pw - iw), std::max(g.S(150), w - iw), -1};
    SendMessageW(g.hStatus, SB_SETPARTS, 3, (LPARAM)parts);
    RECT pr;
    SendMessageW(g.hStatus, SB_GETRECT, 1, (LPARAM)&pr);
    SetWindowPos(g.hProgress, nullptr, pr.left + 2, pr.top + 2, pr.right - pr.left - 4, pr.bottom - pr.top - 4, SWP_NOZORDER);
}

void ShowTab(int idx) {
    g.curTab = idx;
    ShowWindow(g.hLvRepair, idx == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(g.hLvLeft, idx == 1 ? SW_SHOW : SW_HIDE);
    ShowWindow(g.hLvQuar, idx == 2 ? SW_SHOW : SW_HIDE);
    SendMessageW(g.hTab, TCM_SETCURSEL, idx, 0);
}

void SetStatus(const std::wstring& text) { SendMessageW(g.hStatus, SB_SETTEXTW, 0, (LPARAM)text.c_str()); }
void SetInfo(const std::wstring& text) { SendMessageW(g.hStatus, SB_SETTEXTW, 2, (LPARAM)text.c_str()); }

void SetItem(HWND lv, int row, int col, const std::wstring& text) {
    LVITEMW it = {};
    it.iSubItem = col;
    it.pszText = const_cast<wchar_t*>(text.c_str());
    SendMessageW(lv, LVM_SETITEMTEXTW, row, (LPARAM)&it);
}
int InsertItem(HWND lv, int row, const std::wstring& text) {
    LVITEMW it = {};
    it.mask = LVIF_TEXT;
    it.iItem = row;
    it.pszText = const_cast<wchar_t*>(text.c_str());
    return (int)SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
}

std::wstring FormatReportText(const fs::path& file, const Report& r) {
    std::wstring o;
    o += g.TF("rep.file", {PathToUtf8(file)}) + L"\n";
    o += g.TF("rep.type", {KindName(r.kind)}) + L"\n";
    o += g.TF("rep.result", {Tr(g.lang, StatusId(r.status))}) + L"\n\n";
    for (auto& m : r.messages) {
        o += (m.sev == Severity::Error ? L"[x] " : m.sev == Severity::Warning ? L"[!] " : L"[i] ");
        o += W(FormatMsg(g.lang, m)) + L"\n";
    }
    if (!r.outputPath.empty()) o += L"\n" + g.TF("rep.output", {PathToUtf8(r.outputPath)}) + L"\n";
    return o;
}

void SetReportText(const std::wstring& t) { SetWindowTextW(g.hReport, NormalizeNewlines(t).c_str()); }
void AppendLog(const std::wstring& t) {
    g.logText += t;
    SetReportText(g.logText);
    SendMessageW(g.hReport, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(g.hReport, EM_SCROLLCARET, 0, 0);
}

std::wstring ShortDetail(const Report& r) {
    for (auto& m : r.messages) if (m.sev == Severity::Error) return W(FormatMsg(g.lang, m));
    for (auto& m : r.messages) if (m.sev == Severity::Warning) return W(FormatMsg(g.lang, m));
    for (auto it = r.messages.rbegin(); it != r.messages.rend(); ++it) return W(FormatMsg(g.lang, *it));
    return L"";
}

void UpdateRepairRow(int i) {
    const FileItem& f = g.files[i];
    SetItem(g.hLvRepair, i, 3, f.done ? g.T(StatusId(f.report.status)) : (f.statusText.empty() ? g.T("st.pending") : f.statusText));
    SetItem(g.hLvRepair, i, 4, f.done ? ShortDetail(f.report) : L"");
}

void RefreshRepairList() {
    SendMessageW(g.hLvRepair, LVM_DELETEALLITEMS, 0, 0);
    for (size_t i = 0; i < g.files.size(); i++) {
        const FileItem& f = g.files[i];
        int row = InsertItem(g.hLvRepair, (int)i, f.path.filename().wstring());
        SetItem(g.hLvRepair, row, 1, f.kind == FileKind::Unknown ? L"?" : W(KindName(f.kind)));
        SetItem(g.hLvRepair, row, 2, W(HumanSize(f.size)));
        UpdateRepairRow((int)i);
    }
    SetInfo(g.TF("sb.files", {ToStr(g.files.size())}));
}

void RefreshLeftList() {
    SendMessageW(g.hLvLeft, LVM_DELETEALLITEMS, 0, 0);
    for (size_t i = 0; i < g.findings.size(); i++) {
        const Finding& f = g.findings[i];
        int row = InsertItem(g.hLvLeft, (int)i, W(f.ruleName));
        std::string cat = "cat." + f.category;
        std::wstring catText = g.T(cat.c_str());
        if (catText == W(cat)) catText = g.T("cat.other");
        SetItem(g.hLvLeft, row, 1, catText);
        SetItem(g.hLvLeft, row, 2, g.T(("risk." + f.risk).c_str()));
        SetItem(g.hLvLeft, row, 3, W(HumanSize(f.size)));
        SetItem(g.hLvLeft, row, 4, f.programInstalled ? g.T("state.installed") : g.T("state.leftover"));
        SetItem(g.hLvLeft, row, 5, f.path.wstring());
        ListView_SetCheckState(g.hLvLeft, row, f.selectedByDefault ? TRUE : FALSE);
    }
}

void RefreshQuarList() {
    g.qitems = ListQuarantine(g.quarantineDir());
    SendMessageW(g.hLvQuar, LVM_DELETEALLITEMS, 0, 0);
    for (size_t i = 0; i < g.qitems.size(); i++) {
        const QItem& q = g.qitems[i];
        int row = InsertItem(g.hLvQuar, (int)i, q.original.wstring());
        SetItem(g.hLvQuar, row, 1, W(HumanSize(q.size)));
        std::string d = q.created;
        std::replace(d.begin(), d.end(), 'T', ' ');
        SetItem(g.hLvQuar, row, 2, W(d));
        SetItem(g.hLvQuar, row, 3, W(q.rule));
    }
}

void UpdateToolbarState() {
    bool b = g.busy.load();
    for (int id : {IDM_ADD, IDM_ANALYZE, IDM_REPAIR, IDM_SCAN, IDM_QUARANTINE, IDM_RESTORE})
        SendMessageW(g.hTool, TB_ENABLEBUTTON, id, MAKELONG(!b, 0));
    SendMessageW(g.hTool, TB_ENABLEBUTTON, IDM_STOP, MAKELONG(b, 0));
    ShowWindow(g.hProgress, b ? SW_SHOW : SW_HIDE);
    if (!b) SendMessageW(g.hProgress, PBM_SETPOS, 0, 0);
}

}  // namespace

namespace {

UINT MsgRtl() { return IsRtl(g.lang) ? (MB_RTLREADING | MB_RIGHT) : 0; }
void ShowMessage(const std::wstring& text, UINT icon = MB_ICONINFORMATION) {
    MessageBoxW(g.hwnd, text.c_str(), g.T("app.title").c_str(), MB_OK | icon | MsgRtl());
}
bool Confirm(const std::wstring& text) {
    return MessageBoxW(g.hwnd, text.c_str(), g.T("app.title").c_str(), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MsgRtl()) == IDYES;
}

// ---------------------------------------------------------------- background jobs
void PostProgress(double v) {
    static std::atomic<int> last{-1};
    int perm = (int)(v * 1000.0);
    if (perm == last.exchange(perm)) return;
    PostUi([perm] { if (g.hProgress) SendMessageW(g.hProgress, PBM_SETPOS, perm, 0); });
}

void StartJob(std::function<void()> body) {
    g.cancel = false;
    g.busy = true;
    UpdateToolbarState();
    SetStatus(g.T("sb.working"));
    PostProgress(0);
    g.worker = std::thread([body] {
        body();
        PostUi([] {
            if (g.worker.joinable()) g.worker.join();
            g.busy = false;
            UpdateToolbarState();
            SetStatus(g.T("sb.done"));
        });
    });
}

bool IsBusyNotice() {
    if (!g.busy.load()) return false;
    SetStatus(g.T("sb.busy_note"));
    return true;
}

std::vector<int> SelectedRows(HWND lv) {
    std::vector<int> v;
    int i = -1;
    while ((i = ListView_GetNextItem(lv, i, LVNI_SELECTED)) != -1) v.push_back(i);
    return v;
}
std::vector<int> CheckedRows(HWND lv) {
    std::vector<int> v;
    int n = ListView_GetItemCount(lv);
    for (int i = 0; i < n; i++) if (ListView_GetCheckState(lv, i)) v.push_back(i);
    return v;
}

bool HasSupportedExt(const fs::path& p) {
    std::wstring e = p.extension().wstring();
    for (auto& c : e) c = (wchar_t)towlower(c);
    return e == L".mp4" || e == L".m4v" || e == L".mov" || e == L".mkv" || e == L".webm" || e == L".zip";
}

void AddPaths(const std::vector<fs::path>& in) {
    std::vector<fs::path> all;
    std::error_code ec;
    for (auto& p : in) {
        if (fs::is_directory(p, ec)) {
            int n = 0;
            for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && n < 2000; it.increment(ec))
                if (it->is_regular_file(ec) && HasSupportedExt(it->path())) { all.push_back(it->path()); n++; }
        } else if (fs::is_regular_file(p, ec)) all.push_back(p);
    }
    for (auto& p : all) {
        bool dup = false;
        for (auto& f : g.files) if (f.path == p) { dup = true; break; }
        if (dup) continue;
        FileItem fi;
        fi.path = p;
        fi.kind = DetectKind(p);
        fi.size = (uint64_t)fs::file_size(p, ec);
        g.files.push_back(fi);
    }
    ShowTab(0);
    RefreshRepairList();
}

std::vector<fs::path> PickFiles() {
    std::vector<fs::path> out;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return out;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    std::wstring f1 = g.T("dlg.filter_supported"), f2 = g.T("dlg.filter_all");
    COMDLG_FILTERSPEC spec[2] = {{f1.c_str(), L"*.mp4;*.m4v;*.mov;*.mkv;*.webm;*.zip"}, {f2.c_str(), L"*.*"}};
    dlg->SetFileTypes(2, spec);
    dlg->SetTitle(g.T("dlg.open_title").c_str());
    if (SUCCEEDED(dlg->Show(g.hwnd))) {
        IShellItemArray* arr = nullptr;
        if (SUCCEEDED(dlg->GetResults(&arr)) && arr) {
            DWORD n = 0;
            arr->GetCount(&n);
            for (DWORD i = 0; i < n; i++) {
                IShellItem* it = nullptr;
                if (SUCCEEDED(arr->GetItemAt(i, &it)) && it) {
                    PWSTR p = nullptr;
                    if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) { out.push_back(fs::path(p)); CoTaskMemFree(p); }
                    it->Release();
                }
            }
            arr->Release();
        }
    }
    dlg->Release();
    return out;
}

bool PickFolder(fs::path& result) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(g.T("dlg.choose_folder").c_str());
    bool ok = false;
    if (SUCCEEDED(dlg->Show(g.hwnd))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it)) && it) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) { result = fs::path(p); CoTaskMemFree(p); ok = true; }
            it->Release();
        }
    }
    dlg->Release();
    return ok;
}

void SaveReportDialog() {
    IFileSaveDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    COMDLG_FILTERSPEC spec[1] = {{L"Text (*.txt)", L"*.txt"}};
    dlg->SetFileTypes(1, spec);
    dlg->SetDefaultExtension(L"txt");
    dlg->SetFileName(L"TavrynexoReport.txt");
    dlg->SetTitle(g.T("dlg.save_report").c_str());
    if (SUCCEEDED(dlg->Show(g.hwnd))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(dlg->GetResult(&it)) && it) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                int len = GetWindowTextLengthW(g.hReport);
                std::wstring text(len + 1, L'\0');
                GetWindowTextW(g.hReport, &text[0], len + 1);
                text.resize(len);
                std::string u8 = U(text);
                HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
                    DWORD w;
                    WriteFile(h, bom, 3, &w, nullptr);
                    WriteFile(h, u8.data(), (DWORD)u8.size(), &w, nullptr);
                    CloseHandle(h);
                }
                CoTaskMemFree(p);
            }
            it->Release();
        }
    }
    dlg->Release();
}

void OpenFolder(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    ShellExecuteW(g.hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- commands
void DoFiles(bool repair) {
    ShowTab(0);
    if (g.files.empty()) { SetStatus(g.T("sb.ready")); return; }
    std::vector<int> idx = SelectedRows(g.hLvRepair);
    if (idx.empty()) for (size_t i = 0; i < g.files.size(); i++) idx.push_back((int)i);
    struct J { int i; fs::path path; };
    std::vector<J> jobs;
    for (int i : idx) {
        jobs.push_back({i, g.files[i].path});
        g.files[i].done = false;
        g.files[i].statusText = g.T("st.working");
        UpdateRepairRow(i);
    }
    fs::path outDir = g.outDir;
    bool drop = g.dropDamaged;
    StartJob([jobs, repair, outDir, drop] {
        Context ctx;
        ctx.cancel = &g.cancel;
        size_t n = jobs.size();
        for (size_t k = 0; k < n; k++) {
            if (g.cancel.load()) {
                int i = jobs[k].i;
                PostUi([i] { if (i < (int)g.files.size() && !g.files[i].done) { g.files[i].statusText.clear(); UpdateRepairRow(i); } });
                continue;
            }
            ctx.progress = [k, n](double v) { PostProgress(((double)k + v) / (double)n); };
            Report r;
            if (repair) {
                RepairOptions o;
                o.dropDamagedZipEntries = drop;
                r = Repair(jobs[k].path, UniqueOutputPath(jobs[k].path, outDir), o, ctx);
            } else r = Analyze(jobs[k].path, ctx);
            int i = jobs[k].i;
            fs::path p = jobs[k].path;
            PostUi([i, p, r] {
                if (i >= (int)g.files.size() || g.files[i].path != p) return;
                g.files[i].report = r;
                g.files[i].done = true;
                g.files[i].statusText.clear();
                UpdateRepairRow(i);
                if (!r.outputPath.empty()) g.lastOutput = r.outputPath;
                std::wstring txt = FormatReportText(p, r);
                g.logText += txt + L"\n----------------------------------------\n";
                SetReportText(txt);
            });
        }
    });
}

void DoScan() {
    ShowTab(1);
    if (!g.rulesOk) { ShowMessage(g.TF("dlg.rules_error", {g.rulesError}), MB_ICONERROR); return; }
    g.findings.clear();
    RefreshLeftList();
    RuleSet rules = g.rules;
    StartJob([rules] {
        Context ctx;
        ctx.cancel = &g.cancel;
        ctx.progress = [](double v) { PostProgress(v); };
        auto res = ScanLeftovers(rules, ctx, [](const std::string& name) { PostUi([name] { SetStatus(g.TF("sb.scanning", {name})); }); });
        PostUi([res] {
            g.findings = res;
            RefreshLeftList();
            uint64_t total = 0;
            for (auto& f : res) total += f.size;
            SetInfo(g.TF("sb.leftovers", {ToStr(res.size()), HumanSize(total)}));
            std::wstring s = g.TF("left.scan_summary", {ToStr(res.size()), HumanSize(total)});
            g.logText += s + L"\n";
            SetReportText(s + (g.simulation ? L"\n" + g.T("dlg.sim_notice") : L""));
        });
    });
}

std::wstring FormatClean(const CleanResult& cr) {
    std::wstring o;
    if (cr.dryRun) o += g.T("rep.sim_banner") + L"\n";
    for (auto& m : cr.messages) o += W(FormatMsg(g.lang, m)) + L"\n";
    return o;
}

void DoQuarantine() {
    ShowTab(1);
    std::vector<Finding> items;
    uint64_t total = 0;
    for (int i : CheckedRows(g.hLvLeft)) if (i < (int)g.findings.size()) { items.push_back(g.findings[i]); total += g.findings[i].size; }
    if (items.empty()) { ShowMessage(g.T("dlg.nothing_selected")); return; }
    bool sim = g.simulation;
    if (!sim && !Confirm(g.TF("dlg.confirm_clean", {ToStr(items.size()), HumanSize(total)}))) return;
    fs::path qdir = g.quarantineDir();
    StartJob([items, sim, qdir] {
        Context ctx;
        ctx.cancel = &g.cancel;
        ctx.progress = [](double v) { PostProgress(v); };
        CleanResult cr = Quarantine(items, qdir, sim, ctx);
        PostUi([cr, sim] {
            std::wstring txt = FormatClean(cr);
            txt += sim ? g.TF("left.summary_dry", {ToStr(cr.done), HumanSize(cr.bytes)})
                       : g.TF("left.summary_done", {ToStr(cr.done), ToStr(cr.failed), ToStr(cr.skipped), HumanSize(cr.bytes)});
            g.logText += txt + L"\n";
            SetReportText(txt);
            if (!sim) {
                std::vector<Finding> rest;
                std::error_code ec;
                for (auto& f : g.findings) if (fs::exists(f.path, ec)) rest.push_back(f);
                g.findings = rest;
                RefreshLeftList();
                RefreshQuarList();
            }
        });
    });
}

std::vector<QItem> PickedQuarantineItems() {
    std::vector<QItem> out;
    std::vector<int> rows = CheckedRows(g.hLvQuar);
    if (rows.empty()) rows = SelectedRows(g.hLvQuar);
    for (int i : rows) if (i < (int)g.qitems.size()) out.push_back(g.qitems[i]);
    return out;
}

void DoRestore(bool purge) {
    ShowTab(2);
    RefreshQuarList();
    std::vector<QItem> items = PickedQuarantineItems();
    if (items.empty()) { ShowMessage(g.T("dlg.nothing_selected")); return; }
    uint64_t total = 0;
    for (auto& q : items) total += q.size;
    if (purge && !Confirm(g.TF("dlg.confirm_purge", {ToStr(items.size()), HumanSize(total)}))) return;
    fs::path qdir = g.quarantineDir();
    StartJob([items, purge, qdir] {
        Context ctx;
        ctx.cancel = &g.cancel;
        ctx.progress = [](double v) { PostProgress(v); };
        CleanResult cr = purge ? PurgeItems(items, qdir, ctx) : RestoreItems(items, qdir, ctx);
        PostUi([cr, purge] {
            std::wstring txt = FormatClean(cr);
            txt += purge ? g.TF("left.summary_purge", {ToStr(cr.done), HumanSize(cr.bytes)})
                         : g.TF("left.summary_restore", {ToStr(cr.done), ToStr(cr.failed), ToStr(cr.skipped)});
            g.logText += txt + L"\n";
            SetReportText(txt);
            RefreshQuarList();
        });
    });
}

void SelectAll() {
    HWND lv = g.curTab == 0 ? g.hLvRepair : g.curTab == 1 ? g.hLvLeft : g.hLvQuar;
    int n = ListView_GetItemCount(lv);
    if (g.curTab == 0) { for (int i = 0; i < n; i++) ListView_SetItemState(lv, i, LVIS_SELECTED, LVIS_SELECTED); }
    else for (int i = 0; i < n; i++) {
        if (g.curTab == 1 && i < (int)g.findings.size() && g.findings[i].programInstalled) continue;
        ListView_SetCheckState(lv, i, TRUE);
    }
}

void SetLanguage(Lang l) {
    g.lang = l;
    g.logText.clear();
    SaveSettings();
    BuildUi();
}

void ShowAbout() {
    std::wstring text = g.TF("dlg.about", {U(kAppVersion)});
    std::wstring title = g.T("m.about");
    MSGBOXPARAMSW mb = {sizeof mb};
    mb.hwndOwner = g.hwnd;
    mb.hInstance = g.hInst;
    mb.lpszText = text.c_str();
    mb.lpszCaption = title.c_str();
    mb.dwStyle = MB_OK | MB_USERICON | MsgRtl();
    mb.lpszIcon = MAKEINTRESOURCEW(IDI_APP);
    MessageBoxIndirectW(&mb);
}

void OnCommand(int id) {
    switch (id) {
        case IDM_ADD: if (IsBusyNotice()) break; { auto v = PickFiles(); if (!v.empty()) AddPaths(v); } break;
        case IDM_CLEAR: if (IsBusyNotice()) break; g.files.clear(); RefreshRepairList(); break;
        case IDM_ANALYZE: if (IsBusyNotice()) break; DoFiles(false); break;
        case IDM_REPAIR: if (IsBusyNotice()) break; DoFiles(true); break;
        case IDM_SCAN: if (IsBusyNotice()) break; DoScan(); break;
        case IDM_QUARANTINE: if (IsBusyNotice()) break; DoQuarantine(); break;
        case IDM_RESTORE: if (IsBusyNotice()) break; DoRestore(false); break;
        case IDM_PURGE: if (IsBusyNotice()) break; DoRestore(true); break;
        case IDM_STOP: g.cancel = true; break;
        case IDM_SELALL: SelectAll(); break;
        case IDM_SAVEREPORT: SaveReportDialog(); break;
        case IDM_EXIT: PostMessageW(g.hwnd, WM_CLOSE, 0, 0); break;
        case IDM_OPENOUT: {
            std::error_code ec;
            if (!g.lastOutput.empty() && fs::exists(g.lastOutput, ec)) {
                std::wstring arg = L"/select,\"" + g.lastOutput.wstring() + L"\"";
                ShellExecuteW(g.hwnd, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
            } else if (!g.outDir.empty()) OpenFolder(g.outDir);
            else if (!g.files.empty()) OpenFolder(g.files[0].path.parent_path());
            break;
        }
        case IDM_OPENQ: OpenFolder(g.quarantineDir()); break;
        case IDM_RULESINFO:
            if (g.rulesOk) ShowMessage(g.TF("dlg.rules_info", {PathToUtf8(g.rulesPath), ToStr((uint64_t)g.rules.version), ToStr(g.rules.rules.size())}));
            else ShowMessage(g.TF("dlg.rules_error", {g.rulesError}), MB_ICONERROR);
            break;
        case IDM_LANG_EN: SetLanguage(Lang::En); break;
        case IDM_LANG_AR: SetLanguage(Lang::Ar); break;
        case IDM_LANG_ES: SetLanguage(Lang::Es); break;
        case IDM_LANG_JA: SetLanguage(Lang::Ja); break;
        case IDM_SIMULATION:
            g.simulation = !g.simulation;
            SaveSettings();
            BuildMenu();
            if (g.simulation) SetStatus(g.T("sb.sim"));
            break;
        case IDM_OUT_NEXT: g.outDir.clear(); SaveSettings(); BuildMenu(); break;
        case IDM_OUT_CHOOSE: { fs::path p; if (PickFolder(p)) { g.outDir = p; SaveSettings(); BuildMenu(); } } break;
        case IDM_DROPDAMAGED: g.dropDamaged = !g.dropDamaged; SaveSettings(); BuildMenu(); break;
        case IDM_ABOUT: ShowAbout(); break;
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g.hwnd = hwnd;
            g.dpi = (int)GetDpiForWindow(hwnd);
            LoadSettings();
            LoadRulesFile();
            DragAcceptFiles(hwnd, TRUE);
            BuildUi();
            return 0;
        }
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) Layout();
            return 0;
        case WM_GETMINMAXINFO: {
            MINMAXINFO* mm = (MINMAXINFO*)lp;
            mm->ptMinTrackSize.x = g.S(780);
            mm->ptMinTrackSize.y = g.S(520);
            return 0;
        }
        case WM_DPICHANGED: {
            g.dpi = HIWORD(wp);
            const RECT* r = (const RECT*)lp;
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            BuildUi();
            return 0;
        }
        case WM_COMMAND:
            OnCommand(LOWORD(wp));
            return 0;
        case WM_NOTIFY: {
            NMHDR* nh = (NMHDR*)lp;
            if (nh->hwndFrom == g.hTab && nh->code == TCN_SELCHANGE) {
                ShowTab((int)SendMessageW(g.hTab, TCM_GETCURSEL, 0, 0));
                if (g.curTab == 2) RefreshQuarList();
            } else if (nh->hwndFrom == g.hLvRepair && nh->code == LVN_ITEMCHANGED) {
                NMLISTVIEW* nl = (NMLISTVIEW*)lp;
                if ((nl->uChanged & LVIF_STATE) && (nl->uNewState & LVIS_SELECTED) && nl->iItem >= 0 && nl->iItem < (int)g.files.size()) {
                    const FileItem& f = g.files[nl->iItem];
                    SetReportText(f.done ? FormatReportText(f.path, f.report) : g.T("rep.hint_select"));
                }
            }
            return 0;
        }
        case WM_DROPFILES: {
            HDROP hd = (HDROP)wp;
            UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
            std::vector<fs::path> v;
            for (UINT i = 0; i < n; i++) {
                UINT len = DragQueryFileW(hd, i, nullptr, 0);
                std::wstring s(len + 1, L'\0');
                DragQueryFileW(hd, i, &s[0], len + 1);
                s.resize(len);
                v.push_back(fs::path(s));
            }
            DragFinish(hd);
            if (!g.busy.load()) AddPaths(v);
            return 0;
        }
        case WM_APP_CALL: {
            auto* fn = (std::function<void()>*)lp;
            if (fn) { (*fn)(); delete fn; }
            return 0;
        }
        case WM_CLOSE:
            if (g.busy.load()) g.cancel = true;
            if (g.worker.joinable()) g.worker.join();
            SaveSettings();
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g.hwnd = nullptr;
            DestroyControls();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    g.hInst = hInst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = {sizeof wc};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = kClassName;
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExW(&wc);

    ACCEL acc[] = {{FVIRTKEY | FCONTROL, 'O', IDM_ADD}, {FVIRTKEY | FCONTROL, 'T', IDM_ANALYZE}, {FVIRTKEY | FCONTROL, 'R', IDM_REPAIR},
                   {FVIRTKEY | FCONTROL, 'F', IDM_SCAN}, {FVIRTKEY | FCONTROL, 'Q', IDM_QUARANTINE}, {FVIRTKEY | FCONTROL, 'S', IDM_SAVEREPORT},
                   {FVIRTKEY | FCONTROL, 'A', IDM_SELALL}, {FVIRTKEY, VK_ESCAPE, IDM_STOP}};
    g.accel = CreateAcceleratorTableW(acc, (int)(sizeof acc / sizeof acc[0]));

    int sysDpi = (int)GetDpiForSystem();
    HWND hwnd = CreateWindowExW(0, kClassName, L"Tavrynexo Repair Studio", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(1080, sysDpi, 96), MulDiv(720, sysDpi, 96), nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        std::vector<fs::path> files;
        for (int i = 1; i < argc; i++) files.push_back(fs::path(argv[i]));
        LocalFree(argv);
        if (!files.empty()) AddPaths(files);
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (g.accel && TranslateAcceleratorW(g.hwnd ? g.hwnd : hwnd, g.accel, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (g.worker.joinable()) g.worker.join();
    if (g.accel) DestroyAcceleratorTable(g.accel);
    if (g.font) DeleteObject(g.font);
    CoUninitialize();
    return (int)m.wParam;
}
