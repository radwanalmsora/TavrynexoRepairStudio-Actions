// Minimal JSON reader/writer helpers (no external dependency)
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace trs {

struct JsonValue {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<JsonValue> arr;
    std::vector<std::pair<std::string, JsonValue>> obj;

    const JsonValue* get(const std::string& key) const {
        for (auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    std::string getString(const std::string& key, const std::string& def = "") const {
        const JsonValue* v = get(key);
        return (v && v->type == String) ? v->str : def;
    }
    double getNumber(const std::string& key, double def = 0) const {
        const JsonValue* v = get(key);
        return (v && v->type == Number) ? v->num : def;
    }
    bool getBool(const std::string& key, bool def = false) const {
        const JsonValue* v = get(key);
        return (v && v->type == Bool) ? v->b : def;
    }
};

bool ParseJson(const std::string& text, JsonValue& out, std::string* err = nullptr);
std::string JsonEscape(const std::string& s);  // returns the escaped content WITHOUT surrounding quotes

}  // namespace trs
