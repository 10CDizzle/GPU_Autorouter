#include "core/Json.h"

#include <cctype>
#include <charconv>
#include <stdexcept>

const JsonValue* JsonValue::Find(const std::string& key) const
{
    if (type != Type::Object) return nullptr;
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

double JsonValue::NumberOr(const std::string& key, double fallback) const
{
    const JsonValue* v = Find(key);
    return v && v->IsNumber() ? v->number : fallback;
}

std::string JsonValue::StringOr(const std::string& key, const std::string& fallback) const
{
    const JsonValue* v = Find(key);
    return v && v->IsString() ? v->string : fallback;
}

namespace {

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : m_text(text) {}

    JsonValue ParseDocument()
    {
        if (m_text.size() >= 3 && m_text.compare(0, 3, "\xEF\xBB\xBF") == 0) m_pos = 3;
        JsonValue value = ParseValue(0);
        SkipSpace();
        if (m_pos != m_text.size()) Fail("unexpected content after the document");
        return value;
    }

private:
    [[noreturn]] void Fail(const std::string& what) const
    {
        throw std::runtime_error("JSON " + what + " at byte " + std::to_string(m_pos));
    }

    void SkipSpace()
    {
        while (m_pos < m_text.size() &&
               (m_text[m_pos] == ' ' || m_text[m_pos] == '\t' || m_text[m_pos] == '\n' || m_text[m_pos] == '\r')) {
            ++m_pos;
        }
    }

    char Peek()
    {
        SkipSpace();
        if (m_pos >= m_text.size()) Fail("unexpected end of input");
        return m_text[m_pos];
    }

    void Expect(char c)
    {
        if (Peek() != c) Fail(std::string("expected '") + c + "'");
        ++m_pos;
    }

    bool Literal(const char* word)
    {
        const size_t n = std::char_traits<char>::length(word);
        if (m_text.compare(m_pos, n, word) != 0) return false;
        m_pos += n;
        return true;
    }

    JsonValue ParseValue(int depth)
    {
        if (depth > 200) Fail("nesting too deep");
        JsonValue v;
        const char c = Peek();
        if (c == '{') {
            v.type = JsonValue::Type::Object;
            ++m_pos;
            if (Peek() == '}') { ++m_pos; return v; }
            while (true) {
                if (Peek() != '"') Fail("expected a key");
                std::string key = ParseString();
                Expect(':');
                v.object[key] = ParseValue(depth + 1);
                if (Peek() == ',') { ++m_pos; continue; }
                Expect('}');
                return v;
            }
        }
        if (c == '[') {
            v.type = JsonValue::Type::Array;
            ++m_pos;
            if (Peek() == ']') { ++m_pos; return v; }
            while (true) {
                v.array.push_back(ParseValue(depth + 1));
                if (Peek() == ',') { ++m_pos; continue; }
                Expect(']');
                return v;
            }
        }
        if (c == '"') {
            v.type = JsonValue::Type::String;
            v.string = ParseString();
            return v;
        }
        if (Literal("true")) { v.type = JsonValue::Type::Bool; v.boolean = true; return v; }
        if (Literal("false")) { v.type = JsonValue::Type::Bool; return v; }
        if (Literal("null")) return v;

        // Number.
        const size_t start = m_pos;
        while (m_pos < m_text.size() && (std::isdigit(static_cast<unsigned char>(m_text[m_pos])) ||
                                         m_text[m_pos] == '-' || m_text[m_pos] == '+' || m_text[m_pos] == '.' ||
                                         m_text[m_pos] == 'e' || m_text[m_pos] == 'E')) {
            ++m_pos;
        }
        if (m_pos == start) Fail("unexpected character");
        const char* first = m_text.data() + start;
        const char* last = m_text.data() + m_pos;
        auto [ptr, ec] = std::from_chars(first, last, v.number);
        if (ec != std::errc() || ptr != last) Fail("bad number");
        v.type = JsonValue::Type::Number;
        return v;
    }

    void AppendUtf8(std::string& out, unsigned cp)
    {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    unsigned ParseHex4()
    {
        if (m_pos + 4 > m_text.size()) Fail("truncated \\u escape");
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = m_text[m_pos++];
            value <<= 4;
            if (h >= '0' && h <= '9') value |= h - '0';
            else if (h >= 'a' && h <= 'f') value |= h - 'a' + 10;
            else if (h >= 'A' && h <= 'F') value |= h - 'A' + 10;
            else Fail("bad \\u escape");
        }
        return value;
    }

    std::string ParseString()
    {
        ++m_pos; // opening quote
        std::string out;
        while (true) {
            if (m_pos >= m_text.size()) Fail("unterminated string");
            const char c = m_text[m_pos++];
            if (c == '"') return out;
            if (c != '\\') { out += c; continue; }
            if (m_pos >= m_text.size()) Fail("unterminated escape");
            const char e = m_text[m_pos++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    unsigned cp = ParseHex4();
                    if (cp >= 0xD800 && cp <= 0xDBFF && m_text.compare(m_pos, 2, "\\u") == 0) {
                        m_pos += 2;
                        const unsigned low = ParseHex4();
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default: Fail("bad escape");
            }
        }
    }

    const std::string& m_text;
    size_t m_pos = 0;
};

} // namespace

bool ParseJson(const std::string& text, JsonValue& out, std::string& error)
{
    try {
        out = JsonParser(text).ParseDocument();
        error.clear();
        return true;
    } catch (const std::runtime_error& e) {
        error = e.what();
        return false;
    }
}
