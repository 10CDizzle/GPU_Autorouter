#pragma once

// Shared helpers for tests that use the sample boards in tests/pcb_files.

#include "core/PcbData.h"
#include <memory>
#include <string>
#include <vector>

/** Absolute UTF-8 paths of every .kicad_pcb under tests/pcb_files, sorted. */
std::vector<std::string> DiscoverPcbFiles();

/** UTF-8 path of a board given relative to tests/pcb_files. */
std::string PcbFilePath(const std::string& relative);

/** Short name for reports, e.g. "high_density_smd / Thermal_Camera.kicad_pcb". */
std::string BoardTestName(const std::string& path);

/**
 * Parses a board once per test run and caches it. Catch2 re-runs a test case
 * for every leaf SECTION, so without the cache large boards would be re-parsed
 * hundreds of times. Returns nullptr (and sets *error) on failure.
 */
std::shared_ptr<const PcbData> LoadBoardCached(const std::string& path, std::string* error = nullptr);
