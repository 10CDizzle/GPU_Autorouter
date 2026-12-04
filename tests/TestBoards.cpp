#include "TestBoards.h"
#include "core/PcbParser.h"

#include <algorithm>
#include <filesystem>
#include <map>

#ifndef PCB_FILES_PATH
#error "PCB_FILES_PATH is not defined. Check tests/CMakeLists.txt."
#endif

namespace fs = std::filesystem;

namespace {
fs::path PcbFilesDir()
{
    return fs::u8path(PCB_FILES_PATH);
}
} // namespace

std::vector<std::string> DiscoverPcbFiles()
{
    std::vector<std::string> files;
    const fs::path root = PcbFilesDir();
    if (!fs::is_directory(root)) {
        return files;
    }
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file() && entry.path().extension() == ".kicad_pcb") {
            files.push_back(entry.path().u8string());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::string PcbFilePath(const std::string& relative)
{
    return (PcbFilesDir() / fs::u8path(relative)).u8string();
}

std::string BoardTestName(const std::string& path)
{
    const fs::path p = fs::u8path(path);
    const fs::path rel = p.lexically_relative(PcbFilesDir());
    const fs::path parent = rel.parent_path();
    if (parent.empty()) {
        return p.filename().u8string();
    }
    return parent.u8string() + " / " + p.filename().u8string();
}

std::shared_ptr<const PcbData> LoadBoardCached(const std::string& path, std::string* error)
{
    static std::map<std::string, std::shared_ptr<const PcbData>> cache;
    static std::map<std::string, std::string> errors;

    auto it = cache.find(path);
    if (it == cache.end()) {
        PcbParser parser;
        std::shared_ptr<const PcbData> board = parser.parseFile(path);
        it = cache.emplace(path, board).first;
        errors[path] = parser.GetLastError();
    }
    if (error) {
        *error = errors[path];
    }
    return it->second;
}
