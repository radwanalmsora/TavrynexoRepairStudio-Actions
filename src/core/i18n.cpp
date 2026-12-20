#include <cctype>
#include "i18n.h"
#include <cstring>
#include <map>

namespace trs {

Lang ParseLang(const std::string& code) {
    std::string c;
    for (char ch : code) c += (char)std::tolower((unsigned char)ch);
    if (c.compare(0, 2, "ar") == 0) return Lang::Ar;
    if (c.compare(0, 2, "es") == 0) return Lang::Es;
    if (c.compare(0, 2, "ja") == 0) return Lang::Ja;
    return Lang::En;
}
const char* LangCode(Lang l) {
    switch (l) { case Lang::Ar: return "ar"; case Lang::Es: return "es"; case Lang::Ja: return "ja"; default: return "en"; }
}
bool IsRtl(Lang l) { return l == Lang::Ar; }

static const StringEntry* Find(const std::string& id) {
    static std::map<std::string, const StringEntry*> index;
    if (index.empty()) for (size_t i = 0; i < kStringCount; i++) index[kStrings[i].id] = &kStrings[i];
    auto it = index.find(id);
    return it == index.end() ? nullptr : it->second;
}

std::string Tr(Lang l, const std::string& id) {
    const StringEntry* e = Find(id);
    if (!e) return id;
    const char* s = l == Lang::Ar ? e->ar : l == Lang::Es ? e->es : l == Lang::Ja ? e->ja : e->en;
    if (!s || !*s) s = e->en;
    return s;
}

std::string TrFormat(Lang l, const std::string& id, const std::vector<std::string>& args) {
    std::string t = Tr(l, id), out;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == '{' && i + 2 < t.size() + 0 && t[i + 1] >= '0' && t[i + 1] <= '9' && t[i + 2] == '}') {
            size_t n = (size_t)(t[i + 1] - '0');
            if (n < args.size()) out += args[n];
            i += 2;
        } else out += t[i];
    }
    return out;
}

std::string FormatMsg(Lang l, const Message& m) {
    std::vector<std::string> a = m.args;
    for (auto& s : a) if (s.compare(0, 5, "left.") == 0 && Find(s)) s = Tr(l, s);   // translated reasons
    return TrFormat(l, m.id, a);
}

}  // namespace trs
