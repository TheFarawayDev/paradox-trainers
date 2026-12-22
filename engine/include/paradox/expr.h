// Paradox engine: address expressions of cheat file values (CHEAT_FILE.md, "values").
//
// A C++ port of the Paradox RE evaluator (tools/paradox-re/paradox_re/cheatfile.py, parse_address
// and Expr.evaluate). Both implementations are tested against engine/tests/data/expressions.json.
//
//   numbers      0x1F0 (hex needs 0x) or 16
//   names        signature names from sigs.ini (kind = address: an address; kind = value: a number;
//                kind = capture: the pointer captured at the code site, see sigs.h)
//   modules      target.exe+0x10, Game-Win64-Shipping.exe, 'My Game.exe' (quoted when it has spaces)
//   [expr]       reads an 8-byte pointer at expr
//   ptr32(expr)  reads a 4-byte pointer at expr (the pointers of a 32-bit game)
//   ${value}     the current integer value of another value (integer or bool type)
//   + - * ( )    usual precedence, unary minus; all arithmetic on uint64 with wraparound
//   find(list, stride, offset, mask, key)   the object of a list whose u64 at +offset, masked, is key
//   map(table, key)                         the address of the entry of 'key' in a hash table
//   index(list, stride, key)                the position of the element whose first u32 is key
//                (CHEAT_FILE.md, "Lists and tables": the memory layouts they expect)
//
//   Expr e = Expr::parse("[[g_game] + game_off_world] + ${player_index} * country_size");  // throws ExprError
//   uint64_t addr = e.evaluate(env);                                                       // throws ExprError
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "paradox/types.h"

namespace paradox {

// Syntax errors (message names the 1-based position, e.g. "expected ']' at the end") and evaluation
// errors (unknown signature, unreadable pointer, ${} cycle ...).
class ExprError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A value cannot be used right now for a reason that passes by itself or that the player can do
// something about: its capture signature has not fired yet, or is not live any more. what() is a
// sentence for the player ("Waiting for the game to use this value; ..."), without names or
// addresses. The engine shows it as the reason and never reads or writes the value meanwhile.
class ValueWaiting : public ExprError {
public:
    using ExprError::ExprError;
};

// What an expression needs from the outside world. Every function throws ExprError on failure.
struct ExprEnv {
    virtual ~ExprEnv() = default;
    virtual uint64_t sig(const std::string& name) = 0;      // signature result
    virtual uint64_t module(const std::string& name) = 0;   // module base (name compared case-insensitively)
    virtual uint64_t value(const std::string& name) = 0;    // ${name}: current integer value
    virtual uint64_t readPtr(uint64_t address) = 0;         // [expr]: 8-byte read
    // ptr32(), find(), map() and index(): plain bytes; false when they cannot be read.
    virtual bool readBytes(uint64_t address, void* out, size_t n) { (void)address; (void)out; (void)n; return false; }
};

class Expr {
public:
    struct Node {
        enum class Kind : uint8_t { Num, Sig, Module, Ref, Deref, Neg, Add, Sub, Mul, Find, Map, Index, Ptr32 } kind = Kind::Num;
        uint64_t num = 0;
        std::string name;
        std::shared_ptr<const Node> a, b;
        std::vector<std::shared_ptr<const Node>> args;   // Find, Map, Index, Ptr32
    };

    Expr() = default;
    static Expr parse(std::string_view text);   // throws ExprError (same messages as Paradox RE)

    const std::string& text() const { return text_; }
    bool empty() const { return !root_; }
    const Node* root() const { return root_.get(); }

    // Names used, in order of first use, without duplicates.
    std::vector<std::string> signatures() const;
    std::vector<std::string> refs() const;
    std::vector<std::string> modules() const;

    uint64_t evaluate(ExprEnv& env) const;

private:
    std::string text_;
    std::shared_ptr<const Node> root_;
};

// Evaluates named values with ${} references, like Paradox RE's LiveContext: addresses are
// memoised until reset(), reference cycles raise ExprError ("${} cycle: a -> b -> a").
class ValueResolver : public ExprEnv {
public:
    struct Def {
        ValueType type = ValueType::I32;
        Expr expr;
    };
    using LookupFn = std::function<uint64_t(const std::string&)>;          // throws ExprError
    using ReadFn = std::function<bool(uint64_t address, void* out, size_t n)>;

    ValueResolver(const std::map<std::string, Def>* defs, LookupFn sig, LookupFn module, ReadFn read);

    uint64_t address(const std::string& name);   // throws ExprError
    Scalar read(const std::string& name);        // current value; throws ExprError
    void reset();                                // forget memoised addresses

    uint64_t sig(const std::string& name) override;
    uint64_t module(const std::string& name) override;
    uint64_t value(const std::string& name) override;
    uint64_t readPtr(uint64_t address) override;
    bool readBytes(uint64_t address, void* out, size_t n) override { return read_(address, out, n); }

private:
    const std::map<std::string, Def>* defs_;
    LookupFn sig_, module_;
    ReadFn read_;
    std::map<std::string, uint64_t> addr_;
    std::vector<std::string> stack_;
};

std::string hexAddr(uint64_t v);   // "0x7FF6A0001000"

}  // namespace paradox
