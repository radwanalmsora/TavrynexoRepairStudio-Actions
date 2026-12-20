// Localisation (English, Arabic, Spanish, Japanese)
#pragma once
#include "common.h"

namespace trs {

enum class Lang { En = 0, Ar = 1, Es = 2, Ja = 3 };

struct StringEntry { const char* id; const char* en; const char* ar; const char* es; const char* ja; };
extern const StringEntry kStrings[];
extern const size_t kStringCount;

Lang ParseLang(const std::string& code);          // "en" | "ar" | "es" | "ja" (also accepts locale names like "ar-SA")
const char* LangCode(Lang l);
bool IsRtl(Lang l);
std::string Tr(Lang l, const std::string& id);    // falls back to English, then to the id itself
std::string TrFormat(Lang l, const std::string& id, const std::vector<std::string>& args);
std::string FormatMsg(Lang l, const Message& m);   // translates ids passed as arguments too ("left.reason.*")

}  // namespace trs
