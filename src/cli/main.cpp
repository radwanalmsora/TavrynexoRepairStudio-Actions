// trs-cli - command line front end (also used by the automated tests)
#include "../core/i18n.h"
#include "../core/leftovers.h"
#include "../core/platform.h"
#include "../core/repair.h"
#include <cstdio>
#include <cstring>
#include <iostream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using namespace trs;

static Lang g_lang = Lang::En;

static const char* StatusName(RepairStatus s) {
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

static void PrintReport(const fs::path& file, const Report& r) {
    std::printf("%s\n", TrFormat(g_lang, "rep.file", {PathToUtf8(file)}).c_str());
    std::printf("%s\n", TrFormat(g_lang, "rep.type", {KindName(r.kind)}).c_str());
    std::printf("%s\n", TrFormat(g_lang, "rep.result", {Tr(g_lang, StatusName(r.status))}).c_str());
    for (auto& m : r.messages) {
        const char* tag = m.sev == Severity::Error ? "[x]" : m.sev == Severity::Warning ? "[!]" : "[i]";
        std::printf("  %s %s\n", tag, FormatMsg(g_lang, m).c_str());
    }
    if (!r.outputPath.empty()) std::printf("%s\n", TrFormat(g_lang, "rep.output", {PathToUtf8(r.outputPath)}).c_str());
    std::printf("\n");
}

static int ExitFor(RepairStatus s) {
    switch (s) {
        case RepairStatus::Healthy: case RepairStatus::Repaired: return 0;
        case RepairStatus::Failed: case RepairStatus::Unsupported: return 1;
        default: return 3;
    }
}

static void Usage() {
    std::puts(
        "Tavrynexo Repair Studio - command line\n"
        "  trs-cli analyze <file>...                 inspect files (read-only)\n"
        "  trs-cli repair <file> [-o out] [--out-dir dir] [--drop-damaged]\n"
        "  trs-cli scan [--rules rules.json]         list leftovers of uninstalled programs\n"
        "  trs-cli clean [--rules f] [--all] [--apply] [--quarantine-dir d]\n"
        "                                            simulation by default; --apply really moves to quarantine\n"
        "  trs-cli quarantine-list [--quarantine-dir d]\n"
        "  trs-cli restore [--quarantine-dir d]      restore everything from quarantine\n"
        "  trs-cli purge [--quarantine-dir d]        delete the quarantine content permanently\n"
        "options: --lang en|ar|es|ja");
}

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    if (argc < 2) { Usage(); return 2; }
    std::string cmd = argv[1];
    std::vector<std::string> pos;
    std::string rulesPath, outFile, outDir, qDir;
    bool all = false, apply = false, dropDamaged = false;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--lang") g_lang = ParseLang(next());
        else if (a == "--rules") rulesPath = next();
        else if (a == "-o") outFile = next();
        else if (a == "--out-dir") outDir = next();
        else if (a == "--quarantine-dir") qDir = next();
        else if (a == "--all") all = true;
        else if (a == "--apply") apply = true;
        else if (a == "--drop-damaged") dropDamaged = true;
        else pos.push_back(a);
    }
    fs::path quarantine = qDir.empty() ? platform::AppDataDir() / "Quarantine" : PathFromUtf8(qDir);
    Context ctx;

    if (cmd == "analyze") {
        if (pos.empty()) { Usage(); return 2; }
        int worst = 0;
        for (auto& f : pos) { Report r = Analyze(PathFromUtf8(f), ctx); PrintReport(PathFromUtf8(f), r); worst = std::max(worst, ExitFor(r.status)); }
        return worst;
    }
    if (cmd == "repair") {
        if (pos.size() != 1) { Usage(); return 2; }
        fs::path in = PathFromUtf8(pos[0]);
        fs::path out = outFile.empty() ? UniqueOutputPath(in, outDir.empty() ? fs::path() : PathFromUtf8(outDir)) : PathFromUtf8(outFile);
        RepairOptions opt;
        opt.dropDamagedZipEntries = dropDamaged;
        Report r = Repair(in, out, opt, ctx);
        PrintReport(in, r);
        return ExitFor(r.status);
    }
    if (cmd == "scan" || cmd == "clean") {
        fs::path rp = rulesPath.empty() ? fs::path("rules") / "leftovers.json" : PathFromUtf8(rulesPath);
        RuleSet rs;
        std::string err;
        if (!LoadRules(rp, rs, &err)) { std::printf("%s\n", TrFormat(g_lang, "left.rules_error", {err}).c_str()); return 1; }
        std::printf("%s\n", TrFormat(g_lang, "left.rules_loaded", {ToStr(rs.rules.size())}).c_str());
        auto found = ScanLeftovers(rs, ctx);
        uint64_t total = 0;
        for (auto& f : found) {
            total += f.size;
            std::printf("  [%s]%s %s  (%s, %s)\n", f.risk.c_str(), f.programInstalled ? " [installed]" : "", PathToUtf8(f.path).c_str(),
                        f.ruleName.c_str(), HumanSize(f.size).c_str());
        }
        std::printf("%s\n", TrFormat(g_lang, "left.scan_summary", {ToStr(found.size()), HumanSize(total)}).c_str());
        if (cmd == "scan") return 0;
        std::vector<Finding> sel;
        for (auto& f : found) if (all || f.selectedByDefault) sel.push_back(f);
        CleanResult cr = Quarantine(sel, quarantine, !apply, ctx);
        for (auto& m : cr.messages) std::printf("  %s\n", FormatMsg(g_lang, m).c_str());
        if (cr.dryRun) std::printf("%s\n", TrFormat(g_lang, "left.summary_dry", {ToStr(cr.done), HumanSize(cr.bytes)}).c_str());
        else std::printf("%s\n", TrFormat(g_lang, "left.summary_done", {ToStr(cr.done), ToStr(cr.failed), ToStr(cr.skipped), HumanSize(cr.bytes)}).c_str());
        return cr.failed ? 1 : 0;
    }
    if (cmd == "quarantine-list") {
        for (auto& q : ListQuarantine(quarantine))
            std::printf("%s/%s  %s  %s\n", q.session.c_str(), q.id.c_str(), PathToUtf8(q.original).c_str(), HumanSize(q.size).c_str());
        return 0;
    }
    if (cmd == "restore" || cmd == "purge") {
        auto items = ListQuarantine(quarantine);
        CleanResult cr = cmd == "restore" ? RestoreItems(items, quarantine, ctx) : PurgeItems(items, quarantine, ctx);
        for (auto& m : cr.messages) std::printf("  %s\n", FormatMsg(g_lang, m).c_str());
        if (cmd == "restore") std::printf("%s\n", TrFormat(g_lang, "left.summary_restore", {ToStr(cr.done), ToStr(cr.failed), ToStr(cr.skipped)}).c_str());
        else std::printf("%s\n", TrFormat(g_lang, "left.summary_purge", {ToStr(cr.done), HumanSize(cr.bytes)}).c_str());
        return cr.failed ? 1 : 0;
    }
    Usage();
    return 2;
}
