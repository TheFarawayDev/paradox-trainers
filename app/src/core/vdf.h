// Paradox app: a reader for Valve's KeyValues text format (VDF), used by Steam's
// libraryfolders.vdf and appmanifest_<id>.acf.
//
//   "libraryfolders"
//   {
//       "0"  { "path" "C:\\Program Files (x86)\\Steam"  "apps" { "2093410" "123" } }
//   }
//
// Rules: keys and values are quoted strings (escapes \\ \" \n \t) or bare tokens; a key is followed
// by either a value or a { block }; // starts a comment to the end of the line; a trailing
// [$CONDITION] after a value or block is skipped. Key lookup is case-insensitive (Steam is not
// consistent: "LibraryFolders" vs "libraryfolders"). Duplicate keys are kept in order.
#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace paradox::app::vdf {

struct Node {
    std::string key;
    std::string value;            // for leaf nodes
    std::vector<Node> children;   // for blocks
    bool block = false;

    const Node* find(std::string_view key) const;          // first child with this key (case-insensitive)
    std::string get(std::string_view key) const;           // value of a leaf child, "" when missing
};

struct Error {
    std::string message;
    int line = 0;
};

// Parses a whole document into 'out' (a block whose children are the top-level keys).
bool parse(std::string_view text, Node& out, Error* err = nullptr);

}  // namespace paradox::app::vdf
