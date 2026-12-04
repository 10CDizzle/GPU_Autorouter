#ifndef KICAD_SEXP_H
#define KICAD_SEXP_H

#include <string>
#include <variant>
#include <vector>

// An S-expression node is either an atom (a string) or a list of child nodes.
// KiCad files are trees of lists whose first element is an atom naming the
// list, e.g. (at 10.5 20 90) or (net 3 "GND").

class SexpNode;

using SexpList = std::vector<SexpNode>;
using SexpAtom = std::string;

class SexpNode {
public:
    std::variant<SexpAtom, SexpList> value;
    // Where the node is in the parsed text: [begin, end) byte offsets, so a
    // file can be edited in place (e.g. by the board writer).
    size_t begin = 0, end = 0;

    bool isAtom() const { return std::holds_alternative<SexpAtom>(value); }
    bool isList() const { return std::holds_alternative<SexpList>(value); }

    // Throw std::bad_variant_access if the node is of the other kind.
    const SexpAtom& getAtom() const { return std::get<SexpAtom>(value); }
    const SexpList& getList() const { return std::get<SexpList>(value); }

    // Number of children (0 for an atom).
    size_t size() const { return isList() ? getList().size() : 0; }

    // The atom naming this list, i.e. "at" for (at 1 2). Empty if there is none.
    const std::string& head() const;

    // The atom at child index i, or nullptr if out of range or not an atom.
    const std::string* atomAt(size_t i) const;

    // The first child list named `key`, or nullptr.
    const SexpNode* find(const std::string& key) const;

    // All child lists named `key`.
    std::vector<const SexpNode*> findAll(const std::string& key) const;

    // True if any direct child is the bare atom `atom`, e.g. "hide" or "locked".
    bool hasAtom(const std::string& atom) const;
};

#endif // KICAD_SEXP_H
