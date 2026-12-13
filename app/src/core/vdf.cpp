#include "core/vdf.h"

#include <cctype>

namespace paradox::app::vdf {
namespace {

bool iequals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

class Parser {
public:
    explicit Parser(std::string_view t) : t_(t)
    {
        if (t_.size() >= 3 && static_cast<unsigned char>(t_[0]) == 0xEF && static_cast<unsigned char>(t_[1]) == 0xBB &&
            static_cast<unsigned char>(t_[2]) == 0xBF)
            pos_ = 3;
    }

    bool document(Node& out, Error* err)
    {
        out = Node{};
        out.block = true;
        if (!members(out, false)) {
            if (err) *err = Error{error_, line_};
            return false;
        }
        return true;
    }

private:
    enum class Tok { End, Open, Close, String, Error };

    void skipSpace()
    {
        for (;;) {
            while (pos_ < t_.size() && std::isspace(static_cast<unsigned char>(t_[pos_]))) {
                if (t_[pos_] == '\n') ++line_;
                ++pos_;
            }
            if (pos_ + 1 < t_.size() && t_[pos_] == '/' && t_[pos_ + 1] == '/') {
                while (pos_ < t_.size() && t_[pos_] != '\n') ++pos_;
                continue;
            }
            return;
        }
    }

    Tok next(std::string& s)
    {
        skipSpace();
        if (pos_ >= t_.size()) return Tok::End;
        const char c = t_[pos_];
        if (c == '{') {
            ++pos_;
            return Tok::Open;
        }
        if (c == '}') {
            ++pos_;
            return Tok::Close;
        }
        s.clear();
        if (c == '"') {
            ++pos_;
            while (pos_ < t_.size() && t_[pos_] != '"') {
                char ch = t_[pos_++];
                if (ch == '\n') ++line_;
                if (ch == '\\' && pos_ < t_.size()) {
                    const char e = t_[pos_++];
                    switch (e) {
                    case 'n': ch = '\n'; break;
                    case 't': ch = '\t'; break;
                    case '\\': ch = '\\'; break;
                    case '"': ch = '"'; break;
                    default: s.push_back('\\'); ch = e; break;   // unknown escape: keep both characters
                    }
                }
                s.push_back(ch);
            }
            if (pos_ >= t_.size()) {
                error_ = "unterminated string";
                return Tok::Error;
            }
            ++pos_;
            return Tok::String;
        }
        while (pos_ < t_.size() && !std::isspace(static_cast<unsigned char>(t_[pos_])) && t_[pos_] != '{' && t_[pos_] != '}' &&
               t_[pos_] != '"')
            s.push_back(t_[pos_++]);
        return Tok::String;
    }

    // Skips a [$CONDITION] token after a value or block, if there is one.
    void skipCondition()
    {
        const size_t save = pos_;
        const int saveLine = line_;
        skipSpace();
        if (pos_ < t_.size() && t_[pos_] == '[') {
            while (pos_ < t_.size() && t_[pos_] != ']' && t_[pos_] != '\n') ++pos_;
            if (pos_ < t_.size() && t_[pos_] == ']') {
                ++pos_;
                return;
            }
        }
        pos_ = save;
        line_ = saveLine;
    }

    bool members(Node& parent, bool nested)
    {
        if (++depth_ > 64) {
            error_ = "blocks nested too deeply";
            return false;
        }
        std::string key, value;
        for (;;) {
            const Tok k = next(key);
            if (k == Tok::Error) return false;
            if (k == Tok::End) {
                if (nested) {
                    error_ = "missing '}'";
                    return false;
                }
                break;
            }
            if (k == Tok::Close) {
                if (!nested) {
                    error_ = "unexpected '}'";
                    return false;
                }
                break;
            }
            if (k == Tok::Open) {
                error_ = "a block needs a key before '{'";
                return false;
            }
            skipCondition();
            const Tok v = next(value);
            Node n;
            n.key = key;
            if (v == Tok::String) {
                n.value = value;
            } else if (v == Tok::Open) {
                n.block = true;
                if (!members(n, true)) return false;
            } else {
                if (v != Tok::Error) error_ = "key \"" + key + "\" has no value";
                return false;
            }
            skipCondition();
            parent.children.push_back(std::move(n));
        }
        --depth_;
        return true;
    }

    std::string_view t_;
    size_t pos_ = 0;
    int line_ = 1;
    int depth_ = 0;
    std::string error_;
};

}  // namespace

const Node* Node::find(std::string_view k) const
{
    for (const Node& c : children)
        if (iequals(c.key, k)) return &c;
    return nullptr;
}

std::string Node::get(std::string_view k) const
{
    const Node* n = find(k);
    return n && !n->block ? n->value : std::string();
}

bool parse(std::string_view text, Node& out, Error* err)
{
    Parser p(text);
    return p.document(out, err);
}

}  // namespace paradox::app::vdf
