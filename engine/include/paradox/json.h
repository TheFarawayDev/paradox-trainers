// Paradox engine: a small, strict JSON parser (RFC 8259) for cheat files.
//
//   paradox::json::Value doc;
//   paradox::json::Error err;
//   if (!paradox::json::parse(text, doc, err)) printf("%s\n", err.str().c_str());  // "... (line 3, column 7)"
//
// Rules: UTF-8 input (a leading BOM is skipped), objects keep their key order and must not repeat a
// key, strings support every escape including \uXXXX and surrogate pairs, NaN/Infinity are not
// numbers. Numbers keep their text and their kind: an integer literal (no fraction or exponent)
// that fits in int64 or uint64 stays an exact integer (1000000000000000 round-trips), anything
// else is a double.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace paradox::json {

enum class Type : uint8_t { Null, Bool, Number, String, Array, Object };

// Kind of a number: Int (fits int64), UInt (integer literal above INT64_MAX that fits uint64),
// BigInt (integer literal outside both ranges, approximated as a double), Double (has a fraction or
// an exponent; may be inf when the literal overflows, as in Python).
enum class NumKind : uint8_t { Int, UInt, BigInt, Double };

class Value {
public:
    using Member = std::pair<std::string, Value>;

    Value() = default;
    static Value null() { return Value(); }
    static Value boolean(bool b);
    static Value string(std::string s);
    static Value integer(int64_t v);
    static Value number(double v);
    static Value array();
    static Value object();

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool() const { return bool_; }
    const std::string& asString() const { return str_; }

    // Numbers.
    NumKind numKind() const { return kind_; }
    bool isIntegerLiteral() const { return isNumber() && kind_ != NumKind::Double; }
    // True for integer literals and for doubles with no fraction (1.0), like Python's _is_int.
    bool isIntegral() const;
    bool isFinite() const;
    int64_t asInt64() const { return int_; }          // valid for NumKind::Int
    uint64_t asUInt64() const { return uint_; }       // valid for Int >= 0 and UInt
    double asDouble() const { return dbl_; }          // always valid (approximate for big ints)
    const std::string& numberText() const { return str_; }   // the literal as written
    // Text for messages: integers in canonical decimal, doubles as written in the file.
    std::string numberDisplay() const;

    // Arrays and objects.
    const std::vector<Value>& items() const { return items_; }
    std::vector<Value>& items() { return items_; }
    const std::vector<Member>& members() const { return members_; }
    std::vector<Member>& members() { return members_; }
    const Value* find(std::string_view key) const;
    bool has(std::string_view key) const { return find(key) != nullptr; }
    void set(std::string key, Value v);      // replaces or appends (objects only)
    void push(Value v) { items_.push_back(std::move(v)); }
    size_t size() const { return isArray() ? items_.size() : isObject() ? members_.size() : 0; }

    // Where the value starts in the source text (1-based; 0 for built values).
    int line() const { return line_; }
    int column() const { return col_; }

    // Compact JSON text (numbers keep their literal text).
    std::string dump() const;

private:
    friend class Parser;
    Type type_ = Type::Null;
    bool bool_ = false;
    NumKind kind_ = NumKind::Int;
    int64_t int_ = 0;
    uint64_t uint_ = 0;
    double dbl_ = 0;
    std::string str_;                 // string value, or number text
    std::vector<Value> items_;
    std::vector<Member> members_;
    int line_ = 0, col_ = 0;
};

struct Error {
    std::string message;   // "duplicate key \"x\" in a JSON object", "expected ',' or '}'", ...
    int line = 0;          // 1-based
    int column = 0;        // 1-based, in characters (UTF-8 code points)
    std::string str() const;   // "<message> (line L, column C)"
};

// Parses a complete JSON document. Returns false and fills 'err' on the first problem.
bool parse(std::string_view text, Value& out, Error& err);

// Escapes a string as a JSON string literal (with quotes); non-ASCII is written as \uXXXX.
std::string quote(std::string_view s);

}  // namespace paradox::json
