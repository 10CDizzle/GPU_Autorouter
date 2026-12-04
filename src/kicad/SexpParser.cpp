#include "kicad/SexpParser.h"
#include <stdexcept>

namespace {
// std::isspace has undefined behaviour for negative chars (UTF-8 bytes), so
// classify whitespace explicitly.
bool isSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
} // namespace

SexpNode SexpParser::parse(const std::string& input)
{
    SexpParser parser(input);
    SexpNode root = parser.parseNode();
    parser.skipWhitespace();
    if (!parser.eof()) {
        parser.fail("Unexpected content after the top-level expression");
    }
    return root;
}

SexpParser::SexpParser(const std::string& input) : m_input(input)
{
    // Skip a UTF-8 byte order mark if present.
    if (m_input.size() >= 3 && m_input.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        m_pos = 3;
    }
}

void SexpParser::fail(const std::string& message) const
{
    throw std::runtime_error(message + " at byte offset " + std::to_string(m_pos));
}

SexpNode SexpParser::parseNode()
{
    skipWhitespace();
    if (eof()) {
        fail("Unexpected end of input");
    }
    const size_t begin = m_pos;
    if (peek() == ')') {
        fail("Unexpected ')'");
    }
    SexpNode node;
    if (peek() == '(') {
        node.value = parseList();
    } else {
        node.value = parseAtom();
    }
    node.begin = begin;
    node.end = m_pos;
    return node;
}

SexpList SexpParser::parseList()
{
    ++m_pos; // consume '('
    SexpList list;
    while (true) {
        skipWhitespace();
        if (eof()) {
            fail("Unmatched '('");
        }
        if (peek() == ')') {
            ++m_pos;
            return list;
        }
        list.push_back(parseNode());
    }
}

SexpAtom SexpParser::parseAtom()
{
    std::string atom;
    if (peek() == '"') {
        ++m_pos; // opening quote
        while (!eof() && peek() != '"') {
            char c = m_input[m_pos++];
            if (c == '\\' && !eof()) {
                char e = m_input[m_pos++];
                switch (e) {
                    case 'n': atom += '\n'; break;
                    case 't': atom += '\t'; break;
                    case 'r': atom += '\r'; break;
                    default:  atom += e;    break; // \" \\ and anything else
                }
            } else {
                atom += c;
            }
        }
        if (eof()) {
            fail("Unterminated string literal");
        }
        ++m_pos; // closing quote
        return atom;
    }

    while (!eof()) {
        char c = peek();
        if (isSpace(c) || c == '(' || c == ')' || c == '"') {
            break;
        }
        atom += c;
        ++m_pos;
    }
    return atom;
}

void SexpParser::skipWhitespace()
{
    while (!eof() && isSpace(peek())) {
        ++m_pos;
    }
}
