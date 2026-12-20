// Leftover detection (after uninstall) and reversible clean-up through a quarantine folder
#pragma once
#include "common.h"
#include <functional>

namespace trs {

struct Rule {
    std::string id, name, category, risk;       // risk: low | medium | high
    std::vector<std::string> paths;              // templates, %VAR% and * / ? wildcards allowed
    std::vector<std::string> installedHints;     // sub-strings of the program name in "Installed apps"
};
struct RuleSet {
    int version = 0;
    std::vector<Rule> rules;
};
bool LoadRules(const fs::path& jsonFile, RuleSet& out, std::string* err);

struct Finding {
    std::string ruleId, ruleName, category, risk;
    fs::path path;
    bool isDir = false;
    uint64_t size = 0, files = 0;
    bool programInstalled = false;   // the owning program still appears in the installed list -> never removed
    bool selectedByDefault = false;
};

// Read-only. `status` receives short progress strings (current rule name).
std::vector<Finding> ScanLeftovers(const RuleSet& rules, const Context& ctx, const std::function<void(const std::string&)>& status = nullptr);

enum class PathCheck { Ok, NotAbsolute, OutsideAllowed, Protected, ReparsePoint, Missing };
PathCheck ValidateTarget(const fs::path& p);

struct QItem {
    std::string session, id, stored, rule, created;
    fs::path original;
    uint64_t size = 0;
    bool isDir = false;
};

struct CleanResult {
    int done = 0, failed = 0, skipped = 0;
    uint64_t bytes = 0;
    bool dryRun = false;
    std::string session;
    std::vector<Message> messages;
};

// dryRun = true -> nothing is changed, the result only describes what would happen.
CleanResult Quarantine(const std::vector<Finding>& items, const fs::path& baseDir, bool dryRun, const Context& ctx);
std::vector<QItem> ListQuarantine(const fs::path& baseDir);
CleanResult RestoreItems(const std::vector<QItem>& items, const fs::path& baseDir, const Context& ctx);
CleanResult PurgeItems(const std::vector<QItem>& items, const fs::path& baseDir, const Context& ctx);

uint64_t TreeSize(const fs::path& p, uint64_t* fileCount, const Context& ctx);

}  // namespace trs
