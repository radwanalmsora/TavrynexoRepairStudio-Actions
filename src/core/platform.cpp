#include "platform.h"
#include <algorithm>
#include <cstdlib>
#include <ctime>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#endif

namespace trs {
namespace platform {

#ifdef _WIN32
static std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
#endif

std::optional<std::string> GetEnv(const std::string& name) {
#ifdef _WIN32
    std::wstring wn = Widen(name);
    DWORD n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (!n) return std::nullopt;
    std::wstring v(n, L'\0');
    DWORD got = GetEnvironmentVariableW(wn.c_str(), &v[0], n);
    v.resize(got);
    return Narrow(v);
#else
    const char* v = std::getenv(name.c_str());
    if (!v || !*v) return std::nullopt;
    return std::string(v);
#endif
}

std::vector<std::string> InstalledProgramNames() {
    std::vector<std::string> out;
#ifdef _WIN32
    struct Loc { HKEY root; const wchar_t* path; REGSAM view; };
    const Loc locs[] = {
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY},
        {HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_32KEY},
        {HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0},
    };
    for (const Loc& l : locs) {
        HKEY h;
        if (RegOpenKeyExW(l.root, l.path, 0, KEY_READ | l.view, &h) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; i++) {
            wchar_t name[256];
            DWORD nl = 256;
            if (RegEnumKeyExW(h, i, name, &nl, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            HKEY sub;
            if (RegOpenKeyExW(h, name, 0, KEY_READ | l.view, &sub) != ERROR_SUCCESS) continue;
            wchar_t disp[512];
            DWORD sz = sizeof disp - sizeof(wchar_t), type = 0;
            if (RegQueryValueExW(sub, L"DisplayName", nullptr, &type, (LPBYTE)disp, &sz) == ERROR_SUCCESS && type == REG_SZ) {
                disp[sz / sizeof(wchar_t)] = 0;
                out.push_back(Narrow(disp));
            }
            RegCloseKey(sub);
        }
        RegCloseKey(h);
    }
#else
    if (auto v = GetEnv("TRS_FAKE_INSTALLED")) {
        std::string cur;
        for (char c : *v + ";") { if (c == ';') { if (!cur.empty()) out.push_back(cur); cur.clear(); } else cur += c; }
    }
#endif
    for (auto& s : out) for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return out;
}

bool IsReparsePoint(const fs::path& p) {
#ifdef _WIN32
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    std::error_code ec;
    return fs::is_symlink(p, ec);
#endif
}

static void addEnv(std::vector<fs::path>& v, const char* name, const char* sub = nullptr) {
    if (auto e = GetEnv(name)) {
        fs::path p = PathFromUtf8(*e);
        if (sub) p /= sub;
        v.push_back(p);
    }
}

std::vector<fs::path> AllowedRoots() {
    std::vector<fs::path> v;
    addEnv(v, "USERPROFILE");
    addEnv(v, "LOCALAPPDATA");
    addEnv(v, "APPDATA");
    addEnv(v, "PROGRAMDATA");
    return v;
}

std::vector<fs::path> ProtectedPaths() {
    std::vector<fs::path> v = AllowedRoots();
    addEnv(v, "SystemRoot");
    addEnv(v, "ProgramFiles");
    addEnv(v, "ProgramFiles(x86)");
    addEnv(v, "ProgramW6432");
    addEnv(v, "PUBLIC");
    addEnv(v, "OneDrive");
    for (const char* d : {"Documents", "Desktop", "Downloads", "Pictures", "Music", "Videos"}) addEnv(v, "USERPROFILE", d);
    addEnv(v, "LOCALAPPDATA", "Microsoft");
    addEnv(v, "LOCALAPPDATA", "Packages");
    addEnv(v, "LOCALAPPDATA", "Programs");
    addEnv(v, "LOCALAPPDATA", "Temp");
    addEnv(v, "APPDATA", "Microsoft");
    addEnv(v, "PROGRAMDATA", "Microsoft");
#ifdef _WIN32
    const KNOWNFOLDERID* ids[] = {&FOLDERID_Documents, &FOLDERID_Desktop, &FOLDERID_Downloads, &FOLDERID_Pictures,
                                  &FOLDERID_Music, &FOLDERID_Videos, &FOLDERID_Windows, &FOLDERID_ProgramFiles,
                                  &FOLDERID_ProgramFilesX86, &FOLDERID_Profile};
    for (auto* id : ids) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &p)) && p) v.push_back(fs::path(p));
        if (p) CoTaskMemFree(p);
    }
#endif
    return v;
}

fs::path AppDataDir() {
    if (auto e = GetEnv("LOCALAPPDATA")) return PathFromUtf8(*e) / "TavrynexoRepairStudio";
    if (auto e = GetEnv("HOME")) return PathFromUtf8(*e) / ".tavrynexo";
    return fs::temp_directory_path() / "TavrynexoRepairStudio";
}

static std::string fmtTime(const char* fmt) {
    std::time_t t = std::time(nullptr);
    std::tm tmv;
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[64];
    std::strftime(buf, sizeof buf, fmt, &tmv);
    return buf;
}
std::string NowStamp() { return fmtTime("%Y%m%d-%H%M%S"); }
std::string NowIso() { return fmtTime("%Y-%m-%dT%H:%M:%S"); }

}  // namespace platform
}  // namespace trs
