#include "kicad/KicadPcb.h"
#include "kicad/SexpParser.h"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

bool KicadPcb::loadFromFile(const std::string& utf8Path)
{
    m_error.clear();
    std::ifstream file(std::filesystem::u8path(utf8Path), std::ios::binary);
    if (!file.is_open()) {
        m_error = "Could not open file: " + utf8Path;
        return false;
    }

    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!loadFromString(buffer.str())) {
        m_error = utf8Path + ": " + m_error;
        return false;
    }
    return true;
}

bool KicadPcb::loadFromString(const std::string& contents)
{
    m_error.clear();
    try {
        m_rootNode = SexpParser::parse(contents);
    } catch (const std::runtime_error& e) {
        m_error = std::string("S-expression parse error: ") + e.what();
        m_rootNode = SexpNode{};
        return false;
    }
    return true;
}
