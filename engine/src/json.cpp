// Strict JSON parser: see paradox/json.h.
#include "paradox/json.h"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace paradox::json {

Value Value::boolean(bool b) { Value v; v.type_ = Type::Bool; v.bool_ = b; return v; }
Value Value::string(std::string s) { Value v; v.type_ = Type::String; v.str_ = std::move(s); return v; }
Value Value::integer(int64_t i)
{
    Value v;
    v.type_ = Type::Number;
    v.kind_ = NumKind::Int;
    v.int_ = i;
    v.uint_ = static_cast<uint64_t>(i);
    v.dbl_ = static_cast<double>(i);
    v.str_ = std::to_string(i);
    return v;
}
Value Value::number(double d)
{
    Value v;
    v.type_ = Type::Number;
    v.kind_ = NumKind::Double;
    v.dbl_ = d;
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.17g", d);
    v.str_ = buf;
    return v;
}
Value Value::array() { Value v; v.type_ = Type::Array; return v; }
Value Value::object() { Value v; v.type_ = Type::Object; return v; }

bool Value::isIntegral() const
{
    if (!isNumber()) return false;
    if (kind_ != NumKind::Double) return true;
    return std::isfinite(dbl_) && std::floor(dbl_) == dbl_;
}

bool Value::isFinite() const { return isNumber() && std::isfinite(dbl_); }

std::string Value::numberDisplay() const
{
    switch (kind_) {
    case NumKind::Int: return std::to_string(int_);
    case NumKind::UInt: return std::to_string(uint_);
    case NumKind::BigInt: {
        // canonical decimal of the literal: JSON allows no leading zeros, only "-0" differs
        return str_ == "-0" ? "0" : str_;
    }
    case NumKind::Double: return str_;
    }
    return str_;
}

const Value* Value::find(std::string_view key) const
{
    for (const Member& m : members_)
        if (m.first == key) return &m.second;
    return nullptr;
}

void Value::set(std::string key, Value v)
{
    for (Member& m : members_)
        if (m.first == key) { m.second = std::move(v); return; }
    members_.emplace_back(std::move(key), std::move(v));
}

std::string quote(std::string_view s)
{
    std::string out = "\"";
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"') { out += "\\\""; ++i; continue; }
        if (c == '\\') { out += "\\\\"; ++i; continue; }
        if (c == '\n') { out += "\\n"; ++i; continue; }
        if (c == '\r') { out += "\\r"; ++i; continue; }
        if (c == '\t') { out += "\\t"; ++i; continue; }
        if (c < 0x20 || c == 0x7F) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
            ++i;
            continue;
        }
        if (c < 0x80) { out.push_back(static_cast<char>(c)); ++i; continue; }
        // decode UTF-8 (input is assumed valid) and write \uXXXX (surrogate pairs above U+FFFF)
        uint32_t cp = 0;
        size_t n = 0;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 2; }
        else { cp = c & 0x07; n = 3; }
        for (size_t k = 1; k <= n && i + k < s.size(); ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        i += n + 1;
        char b[16];
        if (cp >= 0x10000) {
            cp -= 0x10000;
            std::snprintf(b, sizeof b, "\\u%04x\\u%04x", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
        } else {
            std::snprintf(b, sizeof b, "\\u%04x", cp);
        }
        out += b;
    }
    out.push_back('"');
    return out;
}

std::string Value::dump() const
{
    switch (type_) {
    case Type::Null: return "null";
    case Type::Bool: return bool_ ? "true" : "false";
    case Type::Number: return str_;
    case Type::String: return quote(str_);
    case Type::Array: {
        std::string out = "[";
        for (size_t i = 0; i < items_.size(); ++i) {
            if (i) out += ", ";
            out += items_[i].dump();
        }
        return out + "]";
    }
    case Type::Object: {
        std::string out = "{";
        for (size_t i = 0; i < members_.size(); ++i) {
            if (i) out += ", ";
            out += quote(members_[i].first) + ": " + members_[i].second.dump();
        }
        return out + "}";
    }
    }
    return "null";
}

std::string Error::str() const
{
    return message + " (line " + std::to_string(line) + ", column " + std::to_string(column) + ")";
}

// ------------------------------------------------------------------ parser
class Parser {
public:
    explicit Parser(std::string_view t) : s_(t) {}

    bool run(Value& out, Error& err)
    {
        if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF && static_cast<unsigned char>(s_[1]) == 0xBB &&
            static_cast<unsigned char>(s_[2]) == 0xBF)
            pos_ = 3;
        lineStart_ = pos_;
        try {
            ws();
            if (pos_ >= s_.size()) fail("expected a value, found the end of the text");
            value(out, 0);
            ws();
            if (pos_ < s_.size()) fail("extra data after the JSON value");
        } catch (const Error& e) {
            err = e;
            return false;
        }
        return true;
    }

private:
    std::string_view s_;
    size_t pos_ = 0;
    int line_ = 1;
    size_t lineStart_ = 0;

    int columnAt(size_t p) const
    {
        // 1-based column in code points: count bytes that do not continue a UTF-8 sequence
        int col = 1;
        for (size_t i = lineStart_; i < p && i < s_.size(); ++i)
            if ((static_cast<unsigned char>(s_[i]) & 0xC0) != 0x80) ++col;
        return col;
    }

    [[noreturn]] void failAt(size_t p, const std::string& msg) const
    {
        Error e;
        e.message = msg;
        e.line = line_;
        e.column = columnAt(p);
        throw e;
    }
    [[noreturn]] void fail(const std::string& msg) const { failAt(pos_, msg); }

    void ws()
    {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == '\n') { ++pos_; ++line_; lineStart_ = pos_; }
            else if (c == ' ' || c == '\t' || c == '\r') ++pos_;
            else break;
        }
    }

    static std::string describe(char c)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u < 0x7F) return std::string("'") + c + "'";
        char b[16];
        std::snprintf(b, sizeof b, "byte 0x%02X", u);
        return b;
    }

    void value(Value& out, int depth)
    {
        if (depth > 200) fail("nesting is too deep");
        if (pos_ >= s_.size()) fail("expected a value, found the end of the text");
        out.line_ = line_;
        out.col_ = columnAt(pos_);
        const char c = s_[pos_];
        if (c == '{') { object(out, depth); return; }
        if (c == '[') { array(out, depth); return; }
        if (c == '"') { out.type_ = Type::String; string(out.str_); return; }
        if (c == '-' || (c >= '0' && c <= '9')) { number(out); return; }
        if (literal("true")) { out.type_ = Type::Bool; out.bool_ = true; return; }
        if (literal("false")) { out.type_ = Type::Bool; out.bool_ = false; return; }
        if (literal("null")) { out.type_ = Type::Null; return; }
        if (s_.substr(pos_, 3) == "NaN" || s_.substr(pos_, 8) == "Infinity")
            fail("NaN and Infinity are not numbers in JSON");
        fail("expected a value, found " + describe(c));
    }

    bool literal(std::string_view word)
    {
        if (s_.substr(pos_, word.size()) != word) return false;
        pos_ += word.size();
        return true;
    }

    void object(Value& out, int depth)
    {
        out.type_ = Type::Object;
        ++pos_;   // {
        ws();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return; }
        for (;;) {
            ws();
            if (pos_ >= s_.size()) fail("expected a key string, found the end of the text");
            if (s_[pos_] != '"') fail("expected a key string in double quotes, found " + describe(s_[pos_]));
            const size_t keyPos = pos_;
            std::string key;
            string(key);
            for (const auto& m : out.members_)
                if (m.first == key) failAt(keyPos, "duplicate key " + quote(key) + " in a JSON object");
            ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') fail("expected ':' after the key");
            ++pos_;
            ws();
            Value v;
            value(v, depth + 1);
            out.members_.emplace_back(std::move(key), std::move(v));
            ws();
            if (pos_ >= s_.size()) fail("expected ',' or '}', found the end of the text");
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == '}') { ++pos_; return; }
            fail("expected ',' or '}', found " + describe(s_[pos_]));
        }
    }

    void array(Value& out, int depth)
    {
        out.type_ = Type::Array;
        ++pos_;   // [
        ws();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return; }
        for (;;) {
            ws();
            Value v;
            value(v, depth + 1);
            out.items_.push_back(std::move(v));
            ws();
            if (pos_ >= s_.size()) fail("expected ',' or ']', found the end of the text");
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == ']') { ++pos_; return; }
            fail("expected ',' or ']', found " + describe(s_[pos_]));
        }
    }

    static void putUtf8(std::string& out, uint32_t cp)
    {
        if (cp < 0x80) out.push_back(static_cast<char>(cp));
        else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    uint32_t hex4()
    {
        if (pos_ + 4 > s_.size()) fail("incomplete \\u escape");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_ + i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else fail("bad \\u escape (expected 4 hex digits)");
        }
        pos_ += 4;
        return v;
    }

    void string(std::string& out)
    {
        ++pos_;   // opening quote
        out.clear();
        for (;;) {
            if (pos_ >= s_.size()) fail("unterminated string");
            const unsigned char c = static_cast<unsigned char>(s_[pos_]);
            if (c == '"') { ++pos_; return; }
            if (c < 0x20) fail("control character in a string (write it as an escape such as \\n)");
            if (c == '\\') {
                ++pos_;
                if (pos_ >= s_.size()) fail("unterminated string");
                const char e = s_[pos_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = hex4();
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            const uint32_t lo = hex4();
                            if (lo < 0xDC00 || lo > 0xDFFF) fail("bad \\u escape: a high surrogate must be followed by a low surrogate");
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        } else {
                            fail("bad \\u escape: lone surrogate");
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        fail("bad \\u escape: lone surrogate");
                    }
                    putUtf8(out, cp);
                    break;
                }
                default:
                    pos_ -= 1;
                    fail("bad escape \\" + std::string(1, e));
                }
                continue;
            }
            if (c < 0x80) { out.push_back(static_cast<char>(c)); ++pos_; continue; }
            // validate one UTF-8 sequence
            size_t n = 0;
            uint32_t cp = 0;
            if (c >= 0xC2 && c <= 0xDF) { n = 1; cp = c & 0x1F; }
            else if (c >= 0xE0 && c <= 0xEF) { n = 2; cp = c & 0x0F; }
            else if (c >= 0xF0 && c <= 0xF4) { n = 3; cp = c & 0x07; }
            else fail("invalid UTF-8 in a string");
            for (size_t k = 1; k <= n; ++k) {
                if (pos_ + k >= s_.size()) fail("invalid UTF-8 in a string");
                const unsigned char cc = static_cast<unsigned char>(s_[pos_ + k]);
                if ((cc & 0xC0) != 0x80) fail("invalid UTF-8 in a string");
                cp = (cp << 6) | (cc & 0x3F);
            }
            if ((n == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
                fail("invalid UTF-8 in a string");
            out.append(s_.substr(pos_, n + 1));
            pos_ += n + 1;
        }
    }

    void number(Value& out)
    {
        const size_t start = pos_;
        bool isFloat = false;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || !(s_[pos_] >= '0' && s_[pos_] <= '9')) {
            if (s_.substr(pos_, 8) == "Infinity") fail("NaN and Infinity are not numbers in JSON");
            fail("bad number: a digit must follow '-'");
        }
        if (s_[pos_] == '0') {
            ++pos_;
            if (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') failAt(start, "bad number: leading zeros are not allowed");
        } else {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && s_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            if (pos_ >= s_.size() || !(s_[pos_] >= '0' && s_[pos_] <= '9')) fail("bad number: a digit must follow '.'");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || !(s_[pos_] >= '0' && s_[pos_] <= '9')) fail("bad number: a digit must follow the exponent");
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string text(s_.substr(start, pos_ - start));
        out.type_ = Type::Number;
        out.str_ = text;
        out.dbl_ = std::strtod(text.c_str(), nullptr);   // inf on overflow, like Python's float()
        if (isFloat) {
            out.kind_ = NumKind::Double;
            return;
        }
        errno = 0;
        char* end = nullptr;
        const long long i = std::strtoll(text.c_str(), &end, 10);
        if (errno == 0 && end && *end == '\0') {
            out.kind_ = NumKind::Int;
            out.int_ = i;
            out.uint_ = static_cast<uint64_t>(i);
            return;
        }
        if (text[0] != '-') {
            errno = 0;
            const unsigned long long u = std::strtoull(text.c_str(), &end, 10);
            if (errno == 0 && end && *end == '\0') {
                out.kind_ = NumKind::UInt;
                out.uint_ = u;
                return;
            }
        }
        out.kind_ = NumKind::BigInt;
    }
};

bool parse(std::string_view text, Value& out, Error& err)
{
    out = Value();
    Parser p(text);
    return p.run(out, err);
}

}  // namespace paradox::json
