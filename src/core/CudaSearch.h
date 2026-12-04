#ifndef CORE_CUDA_SEARCH_H
#define CORE_CUDA_SEARCH_H

// GPU path search (CUDA builds only; AUTOROUTER_HAS_CUDA is defined when this
// is compiled in). Plain C++ interface: callers never see CUDA headers.
//
// One thread block runs one search as a parallel label-correcting wavefront
// ("near-far" Bellman-Ford with A* pruning) over the same cost model as
// AStarSearch: every cell on the frontier relaxes its 8 planar neighbours and
// its via in parallel; cells whose f = g + h lies beyond the current band
// wait in a "far" list. The grid's fixed obstacles live on the device for the
// whole run; congestion maps are kept in sync incrementally through
// PathSearch::CongestionChanged / HistoryChanged.

#include "core/PathSearch.h"
#include <memory>
#include <string>

/** Creates the GPU search, or returns nullptr with a reason (no device, not enough memory...). */
std::unique_ptr<PathSearch> CreateCudaSearch(const RoutingGrid& grid, const RoutingSettings& settings,
                                             std::string& error);

/** True if a CUDA device is usable; `description` names it (or says why not). */
bool QueryCudaDevice(std::string& description);

#endif // CORE_CUDA_SEARCH_H
