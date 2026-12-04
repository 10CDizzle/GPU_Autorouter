#ifndef KICAD_SEXP_PARSER_H
#define KICAD_SEXP_PARSER_H

#include "kicad/Sexp.h"
#include <string>

class SexpParser {
public:
    /**
     * @brief Parses a string containing one S-expression into a node tree.
     * Quoted strings support the escapes KiCad writes: \" \\ \n \t \r.
     * @throws std::runtime_error on malformed input.
     */
    static SexpNode parse(const std::string& input);

private:
    explicit SexpParser(const std::string& input);
    SexpNode parseNode();
    SexpList parseList();
    SexpAtom parseAtom();
    void skipWhitespace();
    bool eof() const { return m_pos >= m_input.size(); }
    char peek() const { return eof() ? '\0' : m_input[m_pos]; }
    [[noreturn]] void fail(const std::string& message) const;

    const std::string& m_input;
    size_t m_pos = 0;
};

#endif // KICAD_SEXP_PARSER_H
