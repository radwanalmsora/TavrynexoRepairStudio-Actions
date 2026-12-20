// Thin OS abstraction layer (Windows implementation + POSIX stub used for automated tests)
#pragma once
#include "common.h"
#include <optional>

namespace trs {
namespace platform {

std::optional<std::string> GetEnv(const std::string& name);       // UTF-8
std::vector<std::string> InstalledProgramNames();                  // lower-case UTF-8 DisplayName values
bool IsReparsePoint(const fs::path& p);                            // symlink / junction / mount point
std::vector<fs::path> AllowedRoots();                              // cleanup is limited to these trees
std::vector<fs::path> ProtectedPaths();                            // these (and their parents) are never touched
fs::path AppDataDir();                                             // %LOCALAPPDATA%\TavrynexoRepairStudio
std::string NowStamp();                                            // YYYYMMDD-HHMMSS
std::string NowIso();                                              // 2026-01-31T12:00:00

}  // namespace platform
}  // namespace trs
