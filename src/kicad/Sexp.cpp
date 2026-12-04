#include "kicad/Sexp.h"

namespace {
const std::string kEmpty;
}

const std::string& SexpNode::head() const
{
    if (!isList() || getList().empty() || !getList()[0].isAtom()) {
        return kEmpty;
    }
    return getList()[0].getAtom();
}

const std::string* SexpNode::atomAt(size_t i) const
{
    if (!isList() || i >= getList().size() || !getList()[i].isAtom()) {
        return nullptr;
    }
    return &getList()[i].getAtom();
}

const SexpNode* SexpNode::find(const std::string& key) const
{
    if (!isList()) {
        return nullptr;
    }
    for (const auto& child : getList()) {
        if (child.isList() && child.head() == key) {
            return &child;
        }
    }
    return nullptr;
}

std::vector<const SexpNode*> SexpNode::findAll(const std::string& key) const
{
    std::vector<const SexpNode*> result;
    if (!isList()) {
        return result;
    }
    for (const auto& child : getList()) {
        if (child.isList() && child.head() == key) {
            result.push_back(&child);
        }
    }
    return result;
}

bool SexpNode::hasAtom(const std::string& atom) const
{
    if (!isList()) {
        return false;
    }
    for (const auto& child : getList()) {
        if (child.isAtom() && child.getAtom() == atom) {
            return true;
        }
    }
    return false;
}
