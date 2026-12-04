#ifndef CORE_JSON_H
#define CORE_JSON_H

// Minimal JSON reader for KiCad project files (.kicad_pro). Parses the whole
// document into a tree; no writing, no comments, numbers as double.

#include <map>
#include <memory>
#include <string>
#include <vector>

class JsonValue {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;

    bool IsObject() const { return type == Type::Object; }
    bool IsArray() const { return type == Type::Array; }
    bool IsString() const { return type == Type::String; }
    bool IsNumber() const { return type == Type::Number; }

    /** Member of an object, or nullptr if absent (or this is not an object). */
    const JsonValue* Find(const std::string& key) const;
    /** Number member, or `fallback`. */
    double NumberOr(const std::string& key, double fallback) const;
    /** String member, or `fallback`. */
    std::string StringOr(const std::string& key, const std::string& fallback) const;
};

/**
 * Parses a JSON document. Returns false and sets `error` (with the byte
 * offset) on malformed input.
 */
bool ParseJson(const std::string& text, JsonValue& out, std::string& error);

#endif // CORE_JSON_H
