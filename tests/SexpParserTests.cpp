#include "catch2/catch.hpp"
#include "kicad/SexpParser.h"

#include <stdexcept>

TEST_CASE("Sexp: parses nested lists and atoms", "[kicad][sexp]")
{
    const SexpNode root = SexpParser::parse("(at 1.5 -2 (inner x)) ");
    REQUIRE(root.isList());
    REQUIRE(root.size() == 4);
    CHECK(root.head() == "at");
    CHECK(*root.atomAt(1) == "1.5");
    CHECK(*root.atomAt(2) == "-2");
    CHECK(root.atomAt(3) == nullptr); // a list, not an atom
    CHECK(root.atomAt(99) == nullptr);
    const SexpNode* inner = root.find("inner");
    REQUIRE(inner != nullptr);
    CHECK(*inner->atomAt(1) == "x");
    CHECK(root.find("missing") == nullptr);
}

TEST_CASE("Sexp: quoted strings keep spaces, parentheses and escapes", "[kicad][sexp]")
{
    const SexpNode root = SexpParser::parse(R"SX((net 3 "Net-(U1 Pad3)" "say \"hi\"" "back\\slash" ""))SX");
    CHECK(*root.atomAt(2) == "Net-(U1 Pad3)");
    CHECK(*root.atomAt(3) == "say \"hi\"");
    CHECK(*root.atomAt(4) == "back\\slash");
    CHECK(*root.atomAt(5) == "");
}

TEST_CASE("Sexp: UTF-8 atoms and byte order mark", "[kicad][sexp]")
{
    // Bytes >= 0x80 used to reach std::isspace as negative chars (undefined behaviour).
    const SexpNode root = SexpParser::parse("\xEF\xBB\xBF(net 1 10\xC2\xB5H \"\xCE\xA9\")");
    CHECK(*root.atomAt(2) == "10\xC2\xB5H");
    CHECK(*root.atomAt(3) == "\xCE\xA9");
}

TEST_CASE("Sexp: helper lookups", "[kicad][sexp]")
{
    const SexpNode root = SexpParser::parse("(pad 1 (net 1) hide (net 2))");
    CHECK(root.findAll("net").size() == 2);
    CHECK(root.hasAtom("hide"));
    CHECK_FALSE(root.hasAtom("locked"));
    const SexpNode atom = SexpParser::parse("lonely");
    CHECK(atom.isAtom());
    CHECK(atom.head().empty());
    CHECK(atom.size() == 0);
}

TEST_CASE("Sexp: malformed input throws", "[kicad][sexp]")
{
    CHECK_THROWS_AS(SexpParser::parse(""), std::runtime_error);
    CHECK_THROWS_AS(SexpParser::parse("(a (b c)"), std::runtime_error);
    CHECK_THROWS_AS(SexpParser::parse("(a \"unterminated)"), std::runtime_error);
    CHECK_THROWS_AS(SexpParser::parse(")"), std::runtime_error);
    CHECK_THROWS_AS(SexpParser::parse("(a) (b)"), std::runtime_error);
}
