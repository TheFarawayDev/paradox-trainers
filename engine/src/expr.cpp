// Address expressions: see paradox/expr.h. Token and grammar rules mirror parse_address in
// tools/paradox-re/paradox_re/cheatfile.py, including its error messages.
#include "paradox/expr.h"

#include <algorithm>
#include <cstring>

#include "util.h"

namespace paradox {

using detail::format;
using detail::pyRepr;

std::string hexAddr(uint64_t v) { return detail::hex(v); }

namespace {

enum class Tk : uint8_t { Op, Num, Name, Module, Ref };

struct Token {
    Tk kind;
    char op = 0;
    uint64_t num = 0;
    std::string text;
    size_t at = 0;
};

bool isAlpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isHex(char c) { return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool isNameChar(char c) { return isAlpha(c) || isDigit(c) || c == '_'; }
bool isRunChar(char c) { return isNameChar(c) || c == '.' || c == '-'; }

size_t runLength(std::string_view t, size_t i)
{
    size_t j = i;
    while (j < t.size() && isRunChar(t[j])) ++j;
    return j - i;
}

// The text Paradox RE quotes in "unexpected ..." messages: the run of name characters at 'at', or
// the single character there.
std::string wordAt(std::string_view t, size_t at)
{
    const size_t n = runLength(t, at);
    return std::string(n ? t.substr(at, n) : t.substr(at, 1));
}

std::vector<Token> tokenize(std::string_view t)
{
    std::vector<Token> out;
    size_t i = 0;
    const size_t n = t.size();
    while (i < n) {
        const char c = t[i];
        if (detail::isPySpace(c)) { ++i; continue; }
        if (std::strchr("+-*[](),", c)) {
            Token tk{Tk::Op};
            tk.op = c;
            tk.at = i;
            out.push_back(tk);
            ++i;
            continue;
        }
        if (c == '$') {
            // \$\{([A-Za-z_][A-Za-z0-9_]*)\}
            size_t j = i + 1;
            bool ok = j < n && t[j] == '{';
            size_t nameStart = j + 1;
            if (ok) {
                j = nameStart;
                ok = j < n && (isAlpha(t[j]) || t[j] == '_');
                while (ok && j < n && isNameChar(t[j])) ++j;
                ok = ok && j < n && t[j] == '}';
            }
            if (!ok) throw ExprError(format("bad value reference at position %zu (write ${name})", i + 1));
            Token tk{Tk::Ref};
            tk.text = std::string(t.substr(nameStart, j - nameStart));
            tk.at = i;
            out.push_back(tk);
            i = j + 1;
            continue;
        }
        if (c == '\'') {
            const size_t j = t.find('\'', i + 1);
            if (j == std::string_view::npos)
                throw ExprError(format("unterminated quoted module name at position %zu", i + 1));
            std::string_view name = t.substr(i + 1, j - i - 1);
            // re.search(r"\.(exe|dll)$", name, re.I): '$' also matches before a final newline
            std::string_view chk = name;
            if (!chk.empty() && chk.back() == '\n') chk.remove_suffix(1);
            const bool isMod = detail::endsWithI(chk, ".exe") || detail::endsWithI(chk, ".dll");
            if (!isMod) throw ExprError("quoted name '" + std::string(name) + "' is not a module (.exe or .dll)");
            Token tk{Tk::Module};
            tk.text = std::string(name);
            tk.at = i;
            out.push_back(tk);
            i = j + 1;
            continue;
        }
        const size_t runLen = runLength(t, i);
        if (runLen) {
            const std::string_view run = t.substr(i, runLen);
            size_t best = 0;
            for (size_t p = 1; p + 4 <= run.size(); ++p) {
                if (run[p] != '.') continue;
                const std::string_view suf = run.substr(p + 1, 3);
                if (!detail::iequals(suf, "exe") && !detail::iequals(suf, "dll")) continue;
                if (p + 4 == run.size() || run[p + 4] == '-') best = p + 4;
            }
            if (best) {
                Token tk{Tk::Module};
                tk.text = std::string(run.substr(0, best));
                tk.at = i;
                out.push_back(tk);
                i += best;
                continue;
            }
            if (isDigit(c)) {
                size_t end = i;
                uint64_t v = 0;
                if (c == '0' && i + 2 < n && (t[i + 1] == 'x' || t[i + 1] == 'X') && isHex(t[i + 2])) {
                    end = i + 2;
                    while (end < n && isHex(t[end])) {
                        const char h = t[end];
                        const uint64_t d = isDigit(h) ? static_cast<uint64_t>(h - '0')
                                                      : static_cast<uint64_t>((h | 0x20) - 'a' + 10);
                        v = (v << 4) | d;   // wraps modulo 2^64 like the final mask in Python
                        ++end;
                    }
                } else {
                    while (end < n && isDigit(t[end])) {
                        v = v * 10 + static_cast<uint64_t>(t[end] - '0');
                        ++end;
                    }
                }
                if (end < n && isNameChar(t[end]))
                    throw ExprError(format("bad number %s at position %zu (hex numbers need 0x)",
                                           pyRepr(run).c_str(), i + 1));
                Token tk{Tk::Num};
                tk.num = v;
                tk.at = i;
                out.push_back(tk);
                i = end;
                continue;
            }
            if (isAlpha(c) || c == '_') {
                size_t j = i;
                while (j < n && isNameChar(t[j])) ++j;
                Token tk{Tk::Name};
                tk.text = std::string(t.substr(i, j - i));
                tk.at = i;
                out.push_back(tk);
                i = j;
                continue;
            }
        }
        throw ExprError(format("unexpected %s at position %zu", pyRepr(std::string(1, c)).c_str(), i + 1));
    }
    return out;
}

using NodeP = std::shared_ptr<const Expr::Node>;

NodeP makeNode(Expr::Node::Kind k, NodeP a = nullptr, NodeP b = nullptr)
{
    auto n = std::make_shared<Expr::Node>();
    n->kind = k;
    n->a = std::move(a);
    n->b = std::move(b);
    return n;
}

class ExprParser {
public:
    ExprParser(std::string_view text, std::vector<Token> toks) : text_(text), toks_(std::move(toks)) {}

    NodeP run()
    {
        NodeP node = expr();
        if (pos_ != toks_.size()) unexpected(toks_[pos_].at);
        return node;
    }

private:
    std::string_view text_;
    std::vector<Token> toks_;
    size_t pos_ = 0;

    bool peekOp(char op) const { return pos_ < toks_.size() && toks_[pos_].kind == Tk::Op && toks_[pos_].op == op; }

    [[noreturn]] void unexpected(size_t at) const
    {
        throw ExprError(format("unexpected %s at position %zu", pyRepr(wordAt(text_, at)).c_str(), at + 1));
    }

    void expect(char op)
    {
        if (!peekOp(op)) {
            const std::string where = pos_ < toks_.size() ? format("position %zu", toks_[pos_].at + 1) : "the end";
            throw ExprError(format("expected '%c' at %s", op, where.c_str()));
        }
        ++pos_;
    }

    NodeP expr()
    {
        NodeP node = term();
        while (peekOp('+') || peekOp('-')) {
            const char op = toks_[pos_].op;
            ++pos_;
            NodeP rhs = term();
            node = makeNode(op == '+' ? Expr::Node::Kind::Add : Expr::Node::Kind::Sub, node, rhs);
        }
        return node;
    }

    NodeP term()
    {
        NodeP node = factor();
        while (peekOp('*')) {
            ++pos_;
            NodeP rhs = factor();
            node = makeNode(Expr::Node::Kind::Mul, node, rhs);
        }
        return node;
    }

    // find(a, b, ...) and map(a, b): the name and exactly n arguments
    NodeP call(Expr::Node::Kind k, int n)
    {
        auto node = std::make_shared<Expr::Node>();
        node->kind = k;
        pos_ += 2;   // the name and '('
        for (int i = 0; i < n; ++i) {
            if (i) expect(',');
            node->args.push_back(expr());
        }
        expect(')');
        return node;
    }

    NodeP factor()
    {
        if (pos_ >= toks_.size())
            throw ExprError("incomplete expression: a number, name or [ ... ] is missing at the end");
        const Token& tk = toks_[pos_];
        auto leaf = [&](Expr::Node::Kind k) {
            auto n = std::make_shared<Expr::Node>();
            n->kind = k;
            n->num = tk.num;
            n->name = tk.text;
            ++pos_;
            return NodeP(n);
        };
        switch (tk.kind) {
        case Tk::Num: return leaf(Expr::Node::Kind::Num);
        case Tk::Name:
            if (pos_ + 1 < toks_.size() && toks_[pos_ + 1].kind == Tk::Op && toks_[pos_ + 1].op == '(') {
                if (tk.text == "find") return call(Expr::Node::Kind::Find, 5);
                if (tk.text == "map") return call(Expr::Node::Kind::Map, 2);
                if (tk.text == "index") return call(Expr::Node::Kind::Index, 3);
                if (tk.text == "ptr32") return call(Expr::Node::Kind::Ptr32, 1);
            }
            return leaf(Expr::Node::Kind::Sig);
        case Tk::Module: return leaf(Expr::Node::Kind::Module);
        case Tk::Ref: return leaf(Expr::Node::Kind::Ref);
        case Tk::Op: break;
        }
        if (tk.op == '-') {
            ++pos_;
            return makeNode(Expr::Node::Kind::Neg, factor());
        }
        if (tk.op == '[') {
            ++pos_;
            NodeP inner = expr();
            expect(']');
            return makeNode(Expr::Node::Kind::Deref, inner);
        }
        if (tk.op == '(') {
            ++pos_;
            NodeP inner = expr();
            expect(')');
            return inner;
        }
        unexpected(tk.at);
    }
};

void walk(const Expr::Node* n, Expr::Node::Kind kind, std::vector<std::string>& out)
{
    if (!n) return;
    if (n->kind == kind && std::find(out.begin(), out.end(), n->name) == out.end()) out.push_back(n->name);
    walk(n->a.get(), kind, out);
    walk(n->b.get(), kind, out);
    for (const auto& x : n->args) walk(x.get(), kind, out);
}

// What find() and map() say when the structure is fine and the thing is simply not in it.
constexpr const char* kNotThere = "Not in the game right now. Load a save, or get one of these first.";

template <class T>
T readAs(ExprEnv& env, uint64_t at, const char* what)
{
    T v{};
    if (!env.readBytes(at, &v, sizeof v)) throw ExprError(std::string(what) + ": cannot read " + hexAddr(at));
    return v;
}

// find(list, stride, offset, mask, key). 'list' is {u64 data, u32 capacity, u32 size}; every
// element takes 'stride' bytes and starts with a pointer to an object. The result is the first
// object whose u64 at +offset, masked, equals key.
uint64_t evalFind(ExprEnv& env, uint64_t list, uint64_t stride, uint64_t offset, uint64_t mask, uint64_t key)
{
    constexpr uint32_t kMaxElements = 65536;
    if (stride < 8 || stride > 256 || stride % 8 != 0) throw ExprError("find: the stride must be 8 to 256 and a multiple of 8");
    const uint64_t data = readAs<uint64_t>(env, list, "find");
    const uint32_t capacity = readAs<uint32_t>(env, list + 8, "find"), size = readAs<uint32_t>(env, list + 12, "find");
    if (size > capacity || size > kMaxElements || (size && (data == 0 || data % 8 != 0))) throw ExprError("find: there is no list at " + hexAddr(list));
    std::vector<uint8_t> block(static_cast<size_t>(size * stride));
    if (size && !env.readBytes(data, block.data(), block.size())) throw ExprError("find: cannot read the list at " + hexAddr(list));
    for (uint32_t i = 0; i < size; ++i) {
        uint64_t object = 0, have = 0;
        std::memcpy(&object, block.data() + static_cast<size_t>(i * stride), 8);
        if (object == 0 || object % 8 != 0 || !env.readBytes(object + offset, &have, sizeof have)) continue;
        if ((have & mask) == key) return object;
    }
    throw ValueWaiting(kNotThere);
}

// map(table, key): a chained hash table with u64 keys. 'table' is {u64 index, u32 size, u32
// capacity, u64 nodes, u32, u32 stride}; index[key % capacity] (u32) is the first node of the
// chain, 0xFFFFFFFF ends it; a node is {u32 next, u32 hash, u64 key, value}. The result is the
// address of the value.
uint64_t evalMap(ExprEnv& env, uint64_t table, uint64_t key)
{
    constexpr uint32_t kEnd = 0xFFFFFFFFu;
    const uint64_t index = readAs<uint64_t>(env, table, "map");
    const uint32_t size = readAs<uint32_t>(env, table + 8, "map"), capacity = readAs<uint32_t>(env, table + 12, "map");
    const uint64_t nodes = readAs<uint64_t>(env, table + 16, "map");
    const uint32_t stride = readAs<uint32_t>(env, table + 28, "map");
    if (size == 0) throw ValueWaiting(kNotThere);
    if (capacity == 0 || size > capacity || capacity > 0x1000000 || stride < 16 || stride > 4096 || stride % 8 != 0 || index % 4 != 0 || nodes % 8 != 0)
        throw ExprError("map: there is no table at " + hexAddr(table));
    uint32_t at = readAs<uint32_t>(env, index + 4ull * (static_cast<uint32_t>(key) % capacity), "map");
    for (uint32_t steps = 0; at != kEnd; ++steps) {
        if (at >= capacity || steps >= capacity) throw ExprError("map: there is no table at " + hexAddr(table));
        const uint64_t node = nodes + static_cast<uint64_t>(at) * stride;
        if (readAs<uint64_t>(env, node + 8, "map") == key) return node + 16;
        at = readAs<uint32_t>(env, node, "map");
    }
    throw ValueWaiting(kNotThere);
}

// index(list, stride, key). 'list' as for find(); the elements are plain data of 'stride' bytes. The
// result is the position (0, 1, ...) of the first element whose first u32 equals key.
uint64_t evalIndex(ExprEnv& env, uint64_t list, uint64_t stride, uint64_t key)
{
    if (stride < 4 || stride > 256 || stride % 4 != 0) throw ExprError("index: the stride must be 4 to 256 and a multiple of 4");
    const uint64_t data = readAs<uint64_t>(env, list, "index");
    const uint32_t capacity = readAs<uint32_t>(env, list + 8, "index"), size = readAs<uint32_t>(env, list + 12, "index");
    if (size > capacity || size > 65536 || (size && (data == 0 || data % 4 != 0))) throw ExprError("index: there is no list at " + hexAddr(list));
    std::vector<uint8_t> block(static_cast<size_t>(size * stride));
    if (size && !env.readBytes(data, block.data(), block.size())) throw ExprError("index: cannot read the list at " + hexAddr(list));
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t have = 0;
        std::memcpy(&have, block.data() + static_cast<size_t>(i * stride), 4);
        if (have == key) return i;
    }
    throw ValueWaiting(kNotThere);
}

// ptr32(address): a 4-byte pointer, for 32-bit games. An odd number is not a pointer, as for [ ].
uint64_t evalPtr32(ExprEnv& env, uint64_t address)
{
    uint32_t p = 0;
    if (!env.readBytes(address, &p, sizeof p)) throw ExprError("cannot read the pointer at " + hexAddr(address));
    if (p & 1) throw ExprError("the pointer at " + hexAddr(address) + " is not set yet");
    return p;
}

uint64_t eval(const Expr::Node* n, ExprEnv& env)
{
    using K = Expr::Node::Kind;
    switch (n->kind) {
    case K::Num: return n->num;
    case K::Sig: return env.sig(n->name);
    case K::Module: return env.module(n->name);
    case K::Ref: return env.value(n->name);
    case K::Deref: return env.readPtr(eval(n->a.get(), env));
    case K::Neg: return 0 - eval(n->a.get(), env);
    case K::Add: { const uint64_t a = eval(n->a.get(), env); return a + eval(n->b.get(), env); }
    case K::Sub: { const uint64_t a = eval(n->a.get(), env); return a - eval(n->b.get(), env); }
    case K::Mul: { const uint64_t a = eval(n->a.get(), env); return a * eval(n->b.get(), env); }
    case K::Find:
    case K::Map:
    case K::Index:
    case K::Ptr32: {
        std::vector<uint64_t> v;
        for (const auto& x : n->args) v.push_back(eval(x.get(), env));
        if (n->kind == K::Ptr32) return evalPtr32(env, v[0]);
        if (n->kind == K::Index) return evalIndex(env, v[0], v[1], v[2]);
        return n->kind == K::Find ? evalFind(env, v[0], v[1], v[2], v[3], v[4]) : evalMap(env, v[0], v[1]);
    }
    }
    return 0;
}

}  // namespace

Expr Expr::parse(std::string_view text)
{
    bool blank = true;
    for (char c : text)
        if (!detail::isPySpace(c)) { blank = false; break; }
    if (blank) throw ExprError("empty address expression");
    ExprParser p(text, tokenize(text));
    Expr e;
    e.text_ = std::string(text);
    e.root_ = p.run();
    return e;
}

std::vector<std::string> Expr::signatures() const
{
    std::vector<std::string> out;
    walk(root_.get(), Node::Kind::Sig, out);
    return out;
}

std::vector<std::string> Expr::refs() const
{
    std::vector<std::string> out;
    walk(root_.get(), Node::Kind::Ref, out);
    return out;
}

std::vector<std::string> Expr::modules() const
{
    std::vector<std::string> out;
    walk(root_.get(), Node::Kind::Module, out);
    return out;
}

uint64_t Expr::evaluate(ExprEnv& env) const
{
    if (!root_) throw ExprError("empty address expression");
    return eval(root_.get(), env);
}

// ------------------------------------------------------------------ ValueResolver
ValueResolver::ValueResolver(const std::map<std::string, Def>* defs, LookupFn sig, LookupFn module, ReadFn read)
    : defs_(defs), sig_(std::move(sig)), module_(std::move(module)), read_(std::move(read))
{
}

void ValueResolver::reset()
{
    addr_.clear();
    stack_.clear();
}

uint64_t ValueResolver::sig(const std::string& name) { return sig_(name); }
uint64_t ValueResolver::module(const std::string& name) { return module_(name); }

uint64_t ValueResolver::readPtr(uint64_t address)
{
    uint64_t p = 0;
    if (!read_(address, &p, sizeof p)) throw ExprError("cannot read the pointer at " + hexAddr(address));
    // What [ ] reads is followed as a pointer to an object, and objects are aligned: an odd number is
    // not a pointer. A Unity IL2CPP game keeps exactly such a number (an index with bit 0 set) in a
    // metadata global until its code fills the global in. It must never be followed: the address it
    // gives could by chance be mapped, and a freeze would then write there.
    if (p & 1) throw ExprError("the pointer at " + hexAddr(address) + " is not set yet");
    return p;
}

uint64_t ValueResolver::address(const std::string& name)
{
    auto memo = addr_.find(name);
    if (memo != addr_.end()) return memo->second;
    if (std::find(stack_.begin(), stack_.end(), name) != stack_.end()) {
        std::string path;
        for (const std::string& s : stack_) path += s + " -> ";
        throw ExprError("${} cycle: " + path + name);
    }
    if (!defs_) throw ExprError("no value " + name);
    auto it = defs_->find(name);
    if (it == defs_->end()) throw ExprError("no value " + name);
    stack_.push_back(name);
    uint64_t a = 0;
    try {
        a = it->second.expr.evaluate(*this);
    } catch (...) {
        stack_.pop_back();
        throw;
    }
    stack_.pop_back();
    addr_[name] = a;
    return a;
}

Scalar ValueResolver::read(const std::string& name)
{
    if (!defs_) throw ExprError("no value " + name);
    auto it = defs_->find(name);
    if (it == defs_->end()) throw ExprError("no value " + name);
    const ValueType t = it->second.type;
    const uint64_t a = address(name);
    uint8_t buf[kMaxValueBytes] = {};
    if (!read_(a, buf, typeSize(t))) throw ExprError(format("cannot read %s at %s", typeName(t), hexAddr(a).c_str()));
    return decodeValue(t, buf);
}

uint64_t ValueResolver::value(const std::string& name)
{
    const Scalar s = read(name);
    if (s.kind == Scalar::Kind::Float) throw ExprError("${" + name + "} is a float value");
    return s.toBits64();
}

}  // namespace paradox
