#include <cctype>
#include "leftovers.h"
#include "binio.h"
#include "json.h"
#include "platform.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

namespace trs {
namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string Key(const fs::path& p) {
    std::string s = Lower(p.lexically_normal().generic_u8string());
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

bool IsInside(const std::string& child, const std::string& root) {
    return child.size() > root.size() && child.compare(0, root.size(), root) == 0 && child[root.size()] == '/';
}
bool EqualOrInside(const std::string& child, const std::string& root) {
    return child == root || IsInside(child, root);
}

bool WildMatch(const std::string& pat, const std::string& txt, size_t pi = 0, size_t ti = 0) {
    while (pi < pat.size()) {
        if (pat[pi] == '*') {
            while (pi < pat.size() && pat[pi] == '*') pi++;
            if (pi == pat.size()) return true;
            for (size_t k = ti; k <= txt.size(); k++) if (WildMatch(pat, txt, pi, k)) return true;
            return false;
        }
        if (ti >= txt.size()) return false;
        if (pat[pi] != '?' && pat[pi] != txt[ti]) return false;
        pi++; ti++;
    }
    return ti == txt.size();
}

// expands %VAR% references; returns false when a variable is not defined
bool ExpandEnv(const std::string& in, std::string& out) {
    out.clear();
    for (size_t i = 0; i < in.size();) {
        if (in[i] == '%') {
            size_t j = in.find('%', i + 1);
            if (j == std::string::npos) return false;
            auto v = platform::GetEnv(in.substr(i + 1, j - i - 1));
            if (!v) return false;
            out += *v;
            i = j + 1;
        } else out += in[i++];
    }
    return true;
}

void ExpandGlob(const fs::path& base, std::vector<std::string> comps, size_t idx, std::vector<fs::path>& out) {
    if (idx == comps.size()) { out.push_back(base); return; }
    const std::string& c = comps[idx];
    if (c.find('*') == std::string::npos && c.find('?') == std::string::npos) {
        ExpandGlob(base / PathFromUtf8(c), comps, idx + 1, out);
        return;
    }
    std::error_code ec;
    if (!fs::is_directory(base, ec)) return;
    std::string lp = Lower(c);
    for (fs::directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = Lower(PathToUtf8(it->path().filename()));
        if (WildMatch(lp, name)) ExpandGlob(it->path(), comps, idx + 1, out);
    }
}

std::vector<fs::path> ExpandTemplate(const std::string& tmpl) {
    std::vector<fs::path> out;
    std::string s;
    if (!ExpandEnv(tmpl, s)) return out;
    std::replace(s.begin(), s.end(), '\\', '/');
    // split into components, keeping a leading root ("C:/" or "/")
    std::vector<std::string> comps;
    std::string cur;
    for (char c : s) { if (c == '/') { if (!cur.empty()) comps.push_back(cur); cur.clear(); } else cur += c; }
    if (!cur.empty()) comps.push_back(cur);
    if (comps.empty()) return out;
    fs::path base;
    size_t start = 0;
    if (s[0] == '/') base = "/";
    else if (comps[0].size() == 2 && comps[0][1] == ':') { base = PathFromUtf8(comps[0] + "/"); start = 1; }
    else return out;  // relative templates are not allowed
    ExpandGlob(base, std::vector<std::string>(comps.begin() + start, comps.end()), 0, out);
    return out;
}

std::string SafeName(const std::string& s) {
    std::string o;
    for (unsigned char c : s) o += (std::isalnum(c) || c == '.' || c == '-' || c == '_' || c >= 0x80) ? (char)c : '_';
    if (o.size() > 60) o.resize(60);
    return o;
}

std::string ReadAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// ---- manifest ----
struct Manifest {
    std::string created;
    std::vector<QItem> items;
};

bool ReadManifest(const fs::path& sessionDir, Manifest& m) {
    JsonValue v;
    std::string text = ReadAll(sessionDir / "manifest.json");
    if (!ParseJson(text, v) || v.type != JsonValue::Object) return false;
    m.created = v.getString("created");
    const JsonValue* arr = v.get("items");
    if (!arr || arr->type != JsonValue::Array) return false;
    for (auto& it : arr->arr) {
        QItem q;
        q.session = PathToUtf8(sessionDir.filename());
        q.id = it.getString("id");
        q.stored = it.getString("stored");
        q.rule = it.getString("rule");
        q.created = m.created;
        q.original = PathFromUtf8(it.getString("original"));
        q.size = (uint64_t)it.getNumber("size");
        q.isDir = it.getBool("isDir");
        if (q.stored.empty() || q.original.empty()) continue;
        m.items.push_back(q);
    }
    return true;
}

bool WriteManifest(const fs::path& sessionDir, const Manifest& m) {
    std::ostringstream o;
    o << "{\n  \"version\": 1,\n  \"created\": \"" << JsonEscape(m.created) << "\",\n  \"items\": [";
    for (size_t i = 0; i < m.items.size(); i++) {
        const QItem& q = m.items[i];
        o << (i ? "," : "") << "\n    {\"id\": \"" << JsonEscape(q.id) << "\", \"original\": \"" << JsonEscape(PathToUtf8(q.original))
          << "\", \"stored\": \"" << JsonEscape(q.stored) << "\", \"size\": " << q.size << ", \"rule\": \"" << JsonEscape(q.rule)
          << "\", \"isDir\": " << (q.isDir ? "true" : "false") << "}";
    }
    o << "\n  ]\n}\n";
    fs::path tmp = sessionDir / "manifest.json.tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << o.str();
        f.flush();
        if (!f) return false;
    }
    std::error_code ec;
    fs::remove(sessionDir / "manifest.json", ec);
    fs::rename(tmp, sessionDir / "manifest.json", ec);
    return !ec;
}

// move with rename; falls back to copy + delete across volumes. Returns "" on success or an error text.
// `partial` is set when the copy succeeded but the source could not be removed completely.
std::string MoveTree(const fs::path& from, const fs::path& to, bool* partial) {
    std::error_code ec;
    *partial = false;
    fs::rename(from, to, ec);
    if (!ec) return "";
    uint64_t need = 0, files = 0;
    Context none;
    need = TreeSize(from, &files, none);
    fs::path spaceDir = to.parent_path();
    std::error_code ec2;
    auto sp = fs::space(spaceDir, ec2);
    if (!ec2 && sp.available < need + need / 20 + (1u << 20)) return "no_space";
    fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::copy_symlinks | fs::copy_options::overwrite_existing, ec);
    if (ec) { std::error_code e3; fs::remove_all(to, e3); return ec.message(); }
    fs::remove_all(from, ec);
    if (ec || fs::exists(from, ec2)) *partial = true;
    return "";
}

}  // namespace

bool LoadRules(const fs::path& file, RuleSet& out, std::string* err) {
    std::string text = ReadAll(file);
    if (text.empty()) { if (err) *err = "file missing or empty"; return false; }
    JsonValue v;
    if (!ParseJson(text, v, err) || v.type != JsonValue::Object) { if (err && err->empty()) *err = "invalid JSON"; return false; }
    out = RuleSet();
    out.version = (int)v.getNumber("version");
    const JsonValue* arr = v.get("rules");
    if (!arr || arr->type != JsonValue::Array) { if (err) *err = "'rules' array missing"; return false; }
    std::set<std::string> ids;
    for (auto& r : arr->arr) {
        Rule x;
        x.id = r.getString("id");
        x.name = r.getString("name");
        x.category = r.getString("category", "other");
        x.risk = r.getString("risk", "medium");
        if (x.id.empty() || x.name.empty() || !ids.insert(x.id).second) continue;
        if (x.risk != "low" && x.risk != "medium" && x.risk != "high") x.risk = "high";
        if (auto* p = r.get("paths")) for (auto& s : p->arr) if (s.type == JsonValue::String) x.paths.push_back(s.str);
        if (auto* h = r.get("installed")) for (auto& s : h->arr) if (s.type == JsonValue::String) x.installedHints.push_back(Lower(s.str));
        if (x.paths.empty()) continue;
        out.rules.push_back(std::move(x));
    }
    return true;
}

uint64_t TreeSize(const fs::path& p, uint64_t* fileCount, const Context& ctx) {
    uint64_t total = 0, files = 0;
    std::error_code ec;
    if (!fs::is_directory(p, ec)) {
        total = (uint64_t)fs::file_size(p, ec);
        if (ec) total = 0;
        if (fileCount) *fileCount = 1;
        return total;
    }
    std::vector<fs::path> stack{p};
    while (!stack.empty()) {
        if (ctx.cancelled()) break;
        fs::path d = stack.back();
        stack.pop_back();
        for (fs::directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path& e = it->path();
            if (platform::IsReparsePoint(e)) continue;
            std::error_code e2;
            if (it->is_directory(e2)) stack.push_back(e);
            else { auto sz = it->file_size(e2); if (!e2) total += (uint64_t)sz; files++; }
        }
    }
    if (fileCount) *fileCount = files;
    return total;
}

PathCheck ValidateTarget(const fs::path& p) {
    if (!p.is_absolute()) return PathCheck::NotAbsolute;
    for (auto& part : p) if (part == "..") return PathCheck::NotAbsolute;
    std::error_code ec;
    if (!fs::exists(p, ec) && !platform::IsReparsePoint(p)) return PathCheck::Missing;
    if (platform::IsReparsePoint(p)) return PathCheck::ReparsePoint;
    std::string k = Key(p);
    bool inside = false;
    for (auto& r : platform::AllowedRoots()) if (IsInside(k, Key(r))) inside = true;
    if (!inside) return PathCheck::OutsideAllowed;
    for (auto& pr : platform::ProtectedPaths()) {
        std::string pk = Key(pr);
        if (pk.empty()) continue;
        if (EqualOrInside(pk, k)) return PathCheck::Protected;  // the target equals or CONTAINS a protected folder
    }
    return PathCheck::Ok;
}

std::vector<Finding> ScanLeftovers(const RuleSet& rules, const Context& ctx, const std::function<void(const std::string&)>& status) {
    std::vector<Finding> out;
    std::vector<std::string> installed = platform::InstalledProgramNames();
    std::set<std::string> seen;
    size_t n = 0;
    for (const Rule& r : rules.rules) {
        if (ctx.cancelled()) break;
        ctx.report((double)n++ / (double)std::max<size_t>(1, rules.rules.size()));
        if (status) status(r.name);
        bool inst = false;
        for (auto& h : r.installedHints) {
            for (auto& name : installed) if (name.find(h) != std::string::npos) { inst = true; break; }
            if (inst) break;
        }
        for (const std::string& t : r.paths) {
            for (const fs::path& p : ExpandTemplate(t)) {
                if (ctx.cancelled()) break;
                std::error_code ec;
                if (!fs::exists(p, ec)) continue;
                if (ValidateTarget(p) != PathCheck::Ok) continue;   // unsafe targets are never even listed
                if (!seen.insert(Key(p)).second) continue;
                Finding f;
                f.ruleId = r.id; f.ruleName = r.name; f.category = r.category; f.risk = r.risk;
                f.path = p;
                f.isDir = fs::is_directory(p, ec);
                f.size = TreeSize(p, &f.files, ctx);
                f.programInstalled = inst;
                f.selectedByDefault = (r.risk == "low") && !inst;
                out.push_back(std::move(f));
            }
        }
    }
    // drop findings nested inside another finding (the parent covers them)
    std::vector<Finding> res;
    for (auto& f : out) {
        bool nested = false;
        for (auto& g : out) if (&g != &f && IsInside(Key(f.path), Key(g.path))) { nested = true; break; }
        if (!nested) res.push_back(f);
    }
    ctx.report(1.0);
    return res;
}

CleanResult Quarantine(const std::vector<Finding>& items, const fs::path& baseDir, bool dryRun, const Context& ctx) {
    CleanResult r;
    r.dryRun = dryRun;
    Manifest m;
    fs::path sessionDir;
    std::error_code ec;
    if (!dryRun && !items.empty()) {
        r.session = platform::NowStamp();
        sessionDir = baseDir / r.session;
        for (int i = 2; fs::exists(sessionDir, ec); i++) { r.session = platform::NowStamp() + "-" + std::to_string(i); sessionDir = baseDir / r.session; }
        fs::create_directories(sessionDir, ec);
        if (ec) { r.failed = (int)items.size(); r.messages.push_back({Severity::Error, "common.cannot_write", {PathToUtf8(sessionDir)}}); return r; }
        m.created = platform::NowIso();
    }
    int idx = 0;
    for (const Finding& f : items) {
        if (ctx.cancelled()) { r.messages.push_back({Severity::Warning, "common.cancelled", {}}); break; }
        ctx.report((double)idx / (double)std::max<size_t>(1, items.size()));
        std::string p8 = PathToUtf8(f.path);
        if (f.programInstalled) { r.skipped++; r.messages.push_back({Severity::Warning, "left.installed_skip", {f.ruleName}}); idx++; continue; }
        PathCheck pc = ValidateTarget(f.path);
        if (pc != PathCheck::Ok) {
            const char* why = pc == PathCheck::Protected ? "left.reason.protected" : pc == PathCheck::Missing ? "left.reason.missing" : pc == PathCheck::ReparsePoint ? "left.reason.reparse" : "left.reason.not_allowed";
            r.skipped++;
            r.messages.push_back({Severity::Warning, "left.blocked", {p8, why}});
            idx++;
            continue;
        }
        uint64_t files = 0;
        uint64_t size = TreeSize(f.path, &files, ctx);
        if (dryRun) {
            r.done++; r.bytes += size;
            r.messages.push_back({Severity::Info, "left.would_move", {p8, HumanSize(size)}});
            idx++;
            continue;
        }
        char idbuf[16];
        snprintf(idbuf, sizeof idbuf, "%03d", ++idx);
        QItem q;
        q.session = r.session; q.id = idbuf; q.rule = f.ruleId; q.original = f.path; q.size = size; q.isDir = fs::is_directory(f.path, ec); q.created = m.created;
        q.stored = std::string(idbuf) + "_" + SafeName(PathToUtf8(f.path.filename()));
        bool partial = false;
        std::string err = MoveTree(f.path, sessionDir / PathFromUtf8(q.stored), &partial);
        if (!err.empty()) {
            r.failed++;
            r.messages.push_back({Severity::Error, err == "no_space" ? "left.no_space" : "left.failed", {p8, err}});
            continue;
        }
        m.items.push_back(q);
        WriteManifest(sessionDir, m);   // after every item, so an interruption never loses track of moved data
        r.done++; r.bytes += size;
        r.messages.push_back({Severity::Info, "left.moved", {p8, HumanSize(size)}});
        if (partial) r.messages.push_back({Severity::Warning, "left.partial", {p8}});
    }
    if (!dryRun && m.items.empty() && !sessionDir.empty()) { fs::remove_all(sessionDir, ec); r.session.clear(); }
    ctx.report(1.0);
    return r;
}

std::vector<QItem> ListQuarantine(const fs::path& baseDir) {
    std::vector<QItem> out;
    std::error_code ec;
    if (!fs::is_directory(baseDir, ec)) return out;
    std::vector<fs::path> dirs;
    for (fs::directory_iterator it(baseDir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_directory(ec)) dirs.push_back(it->path());
    std::sort(dirs.begin(), dirs.end());
    for (auto& d : dirs) {
        Manifest m;
        if (!ReadManifest(d, m)) continue;
        for (auto& q : m.items) out.push_back(q);
    }
    return out;
}

static bool RemoveFromManifest(const fs::path& sessionDir, const std::set<std::string>& ids) {
    Manifest m;
    if (!ReadManifest(sessionDir, m)) return false;
    std::vector<QItem> rest;
    for (auto& q : m.items) if (!ids.count(q.id)) rest.push_back(q);
    std::error_code ec;
    if (rest.empty()) { fs::remove_all(sessionDir, ec); return !ec; }
    m.items = rest;
    return WriteManifest(sessionDir, m);
}

CleanResult RestoreItems(const std::vector<QItem>& items, const fs::path& baseDir, const Context& ctx) {
    CleanResult r;
    std::map<std::string, std::set<std::string>> doneBySession;
    size_t idx = 0;
    for (const QItem& q : items) {
        if (ctx.cancelled()) { r.messages.push_back({Severity::Warning, "common.cancelled", {}}); break; }
        ctx.report((double)idx++ / (double)std::max<size_t>(1, items.size()));
        std::string o8 = PathToUtf8(q.original);
        fs::path src = baseDir / PathFromUtf8(q.session) / PathFromUtf8(q.stored);
        std::error_code ec;
        if (!fs::exists(src, ec)) { r.failed++; r.messages.push_back({Severity::Error, "left.restore_missing", {o8}}); continue; }
        if (fs::exists(q.original, ec)) { r.skipped++; r.messages.push_back({Severity::Warning, "left.restore_conflict", {o8}}); continue; }
        // the destination must still be inside the allowed area (a manifest could have been edited by hand)
        std::string k = Key(q.original);
        bool inside = false;
        for (auto& root : platform::AllowedRoots()) if (IsInside(k, Key(root))) inside = true;
        if (!inside) { r.skipped++; r.messages.push_back({Severity::Warning, "left.blocked", {o8, "left.reason.not_allowed"}}); continue; }
        fs::create_directories(q.original.parent_path(), ec);
        bool partial = false;
        std::string err = MoveTree(src, q.original, &partial);
        if (!err.empty()) { r.failed++; r.messages.push_back({Severity::Error, "left.restore_failed", {o8, err}}); continue; }
        r.done++; r.bytes += q.size;
        r.messages.push_back({Severity::Info, "left.restored", {o8}});
        doneBySession[q.session].insert(q.id);
    }
    for (auto& kv : doneBySession) RemoveFromManifest(baseDir / PathFromUtf8(kv.first), kv.second);
    ctx.report(1.0);
    return r;
}

CleanResult PurgeItems(const std::vector<QItem>& items, const fs::path& baseDir, const Context& ctx) {
    CleanResult r;
    std::map<std::string, std::set<std::string>> doneBySession;
    for (const QItem& q : items) {
        if (ctx.cancelled()) break;
        fs::path src = baseDir / PathFromUtf8(q.session) / PathFromUtf8(q.stored);
        // only ever delete inside the quarantine folder
        if (!IsInside(Key(src), Key(baseDir))) { r.skipped++; continue; }
        std::error_code ec;
        fs::remove_all(src, ec);
        if (ec || fs::exists(src, ec)) { r.failed++; r.messages.push_back({Severity::Error, "left.failed", {PathToUtf8(q.original), "delete"}}); continue; }
        r.done++; r.bytes += q.size;
        r.messages.push_back({Severity::Info, "left.purged", {PathToUtf8(q.original)}});
        doneBySession[q.session].insert(q.id);
    }
    for (auto& kv : doneBySession) RemoveFromManifest(baseDir / PathFromUtf8(kv.first), kv.second);
    ctx.report(1.0);
    return r;
}

}  // namespace trs
