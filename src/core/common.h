// Tavrynexo Repair Studio - core common types
#pragma once
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace trs {
namespace fs = std::filesystem;

enum class Severity { Info, Warning, Error };

// A message is a translatable id plus positional arguments ({0}, {1}, ...).
struct Message {
    Severity sev = Severity::Info;
    std::string id;
    std::vector<std::string> args;
};

enum class FileKind { Unknown, MP4, MKV, ZIP, SevenZip, RAR };
enum class RepairStatus { Healthy, NeedsRepair, Repaired, Partial, Damaged, Failed, Unsupported };
// Damaged = the container structure is fine but some stored data fails its integrity check (nothing to rebuild)

struct Report {
    FileKind kind = FileKind::Unknown;
    RepairStatus status = RepairStatus::Failed;
    std::vector<Message> messages;
    uint64_t inputSize = 0;
    uint64_t outputSize = 0;
    fs::path outputPath;

    void add(Severity s, const std::string& id, std::vector<std::string> args = {}) {
        messages.push_back(Message{s, id, std::move(args)});
    }
    void info(const std::string& id, std::vector<std::string> a = {}) { add(Severity::Info, id, std::move(a)); }
    void warn(const std::string& id, std::vector<std::string> a = {}) { add(Severity::Warning, id, std::move(a)); }
    void error(const std::string& id, std::vector<std::string> a = {}) { add(Severity::Error, id, std::move(a)); }
};

// Progress / cancellation context shared by long operations.
struct Context {
    std::function<void(double)> progress;       // 0.0 .. 1.0
    const std::atomic<bool>* cancel = nullptr;
    bool cancelled() const { return cancel && cancel->load(); }
    void report(double v) const { if (progress) progress(v < 0 ? 0 : (v > 1 ? 1 : v)); }
};

inline std::string ToStr(uint64_t v) { return std::to_string(v); }
std::string HumanSize(uint64_t bytes);
std::string PathToUtf8(const fs::path& p);
fs::path PathFromUtf8(const std::string& s);
}  // namespace trs
