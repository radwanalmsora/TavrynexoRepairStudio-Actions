// Public API for file analysis and repair
#pragma once
#include "common.h"

namespace trs {

struct RepairOptions {
    bool keepPartialZipEntries = true;   // salvage the readable prefix of a truncated last ZIP entry
    bool dropDamagedZipEntries = false;  // leave out ZIP entries whose CRC check fails
};

// Detects the type by content (not by extension).
FileKind DetectKind(const fs::path& file);
std::string KindName(FileKind k);

// Read-only inspection. Never modifies or writes anything.
Report Analyze(const fs::path& in, const Context& ctx = {});

// Writes a repaired COPY to `out`. The original is never modified.
Report Repair(const fs::path& in, const fs::path& out, const RepairOptions& opt = {}, const Context& ctx = {});

// "name.repaired.ext", "name.repaired (2).ext", ... inside outDir (or next to the input if empty)
fs::path UniqueOutputPath(const fs::path& in, const fs::path& outDir = {});

// Format-specific entry points (used by Analyze/Repair)
Report Mp4Process(const fs::path& in, const fs::path* out, const Context& ctx);
Report MkvProcess(const fs::path& in, const fs::path* out, const Context& ctx);
Report ZipProcess(const fs::path& in, const fs::path* out, const RepairOptions& opt, const Context& ctx);

}  // namespace trs
