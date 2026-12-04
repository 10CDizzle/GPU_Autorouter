// GPU path search: see core/CudaSearch.h for the overview.
//
// Per search, one thread block keeps, for every cell it reaches, a packed
// 64-bit label (float cost << 32 | parent cell) updated with atomicMin, so a
// cell's cost and the parent that achieved it always change together. The
// frontier is a list of cells; each round every thread takes one cell and
// relaxes its neighbours:
//   - a cell whose f = g + h is not below the best goal cost found so far is
//     dropped (A* pruning; h is the same admissible octile bound as the CPU);
//   - a cell whose f lies beyond the current band waits in the "far" list;
//     when the near lists run dry the band moves to the smallest waiting f.
// Cells may be relaxed more than once (label correcting); the search ends when
// no cell with f below the best goal cost remains, so the result is a
// cheapest path under the same cost model as AStarSearch. Like the CPU search,
// the bend cost is judged from a cell's current parent.

#include "core/CudaSearch.h"

#include <cuda_runtime.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace {

constexpr int kBlock = 1024;
constexpr int kGroup = 8; // threads per expanded cell
constexpr int kMaxLayers = 32;
constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr unsigned long long kInfLabel = ~0ull;
constexpr uint32_t kInfBits = 0x7F800000u; // +infinity as float bits
// Best-goal label before any goal is reached: cost +infinity (never NaN).
constexpr unsigned long long kNoGoal = (static_cast<unsigned long long>(kInfBits) << 32) | kNone;

/** Fixed per-run parameters (passed by value; < 4 KB). */
struct GridParams {
    int nx, ny, nl;
    uint32_t stride; // nx * ny
    float pitch;
    uint32_t allowed; // allowed layers that exist (bit l = layer l)
    float viaCost, bendCost, delta;
    float dirFactor[kMaxLayers][8];
};

/** History costs are stored as fixed point next to the usage counts. */
constexpr float kHistoryScale = 1024.0f;

/**
 * Device maps of one rule set, packed so a neighbour costs two loads:
 * cell[i] = (track owner, pad net) and congestion[i] = usage | history << 16.
 */
struct RuleSetParams {
    const int2* cell;
    uint32_t* congestion;
    const int32_t* viaOwner;
    uint16_t* viaUsage;
};

/** Per-search scratch arrays (cells entries each). Labels are kInfLabel and stamps 0 between searches. */
struct ScratchParams {
    unsigned long long* label;
    uint32_t* nextStamp; // round whose list holds the cell
    uint32_t* farStamp;  // band whose far list holds the cell
    uint32_t* goalStamp;
    uint32_t* list[3];
    uint32_t* touched;
    uint32_t* expand; // cells of the current round to expand
    uint32_t capacity;
};

struct QueryParams {
    int net, strict, ruleSet;
    float presentFactor;
    float heuristicWeight; // > 1: weighted A* (paths at most this much costlier than the cheapest)
    int wx0, wy0, wx1, wy1; // window, inclusive, clamped to the grid
    int tx0, ty0, tx1, ty1; // target bounding box (heuristic)
    int bx0, by0, bx1, by1; // target bound box (off if bx1 < bx0): outside, h >= distance to it + boundCost
    float boundCost;
    const float* boundDist; // inside the box: h >= boundDist[(l * bh + y - by0) * bw + x - bx0] (device memory)
    int bw, bh;
    uint32_t generation;
    const uint32_t* sources;
    uint32_t sourceCount;
    const uint32_t* targets;
    uint32_t targetCount;
    uint32_t* outPath; // cells from source to target
    uint32_t outCapacity;
};

struct QueryResult {
    uint32_t found, length, expansions, rounds, overflow;
    float cost;
    unsigned long long cycles; // SM clock cycles the search took (diagnostics)
};

__device__ __forceinline__ unsigned long long Label(float g, uint32_t parent)
{
    return (static_cast<unsigned long long>(__float_as_uint(g)) << 32) | parent;
}

__device__ __forceinline__ float CostOf(unsigned long long label)
{
    return __uint_as_float(static_cast<uint32_t>(label >> 32));
}

__device__ __forceinline__ unsigned long long LoadLabel(const unsigned long long* p)
{
    return *reinterpret_cast<const volatile unsigned long long*>(p);
}

/** Step index (circular order, as on the CPU) of a unit move, or -1. */
__device__ __forceinline__ int StepIndex(int dx, int dy)
{
    if (dx < -1 || dx > 1 || dy < -1 || dy > 1) return -1;
    // Indexed by (dy + 1) * 3 + (dx + 1); 15 marks "no move".
    constexpr unsigned long long kTable = 5ull | 6ull << 4 | 7ull << 8 | 4ull << 12 | 15ull << 16 | 0ull << 20 |
                                          3ull << 24 | 2ull << 28 | 1ull << 32;
    const int d = static_cast<int>((kTable >> (4 * ((dy + 1) * 3 + dx + 1))) & 15);
    return d == 15 ? -1 : d;
}

/** One search per block. */
__global__ void __launch_bounds__(kBlock)
    SearchKernel(const GridParams g, const RuleSetParams* __restrict__ ruleSets,
                 const ScratchParams* __restrict__ scratches, const QueryParams* __restrict__ queries,
                 QueryResult* results)
{
    __shared__ QueryParams sq;
    __shared__ RuleSetParams sr;
    __shared__ ScratchParams ss;
    __shared__ unsigned long long sBest; // Label(cost, goal cell)
    __shared__ uint32_t sCount[3];
    __shared__ int sCur, sNext, sFar;
    __shared__ uint32_t sTouched, sExpansions, sRound, sBand, sMinFar, sMinStart, sLength, sOverflow, sExpandCount;
    __shared__ float sThreshold;
    __shared__ int sDone;

    const int tid = threadIdx.x;
    const long long startClock = clock64();
    if (tid == 0) {
        sq = queries[blockIdx.x];
        sr = ruleSets[sq.ruleSet];
        ss = scratches[blockIdx.x];
        sBest = kNoGoal;
        sCount[0] = sCount[1] = sCount[2] = 0;
        sCur = 0;
        sNext = 1;
        sFar = 2;
        sTouched = sExpansions = sLength = sOverflow = sExpandCount = 0;
        sRound = sBand = 1;
        sMinFar = sMinStart = kInfBits;
        sDone = 0;
    }
    __syncthreads();
    const QueryParams q = sq;
    const RuleSetParams r = sr;
    const ScratchParams sc = ss;
    const int nx = g.nx;
    const float pitch = g.pitch;

    auto octile = [](int dx, int dy) {
        const int lo = min(dx, dy), hi = max(dx, dy);
        return static_cast<float>(hi - lo) + 1.41421356f * static_cast<float>(lo);
    };
    // As on the CPU: octile distance to the targets; with a target bound, at
    // least the distance to its box plus the cost from its edge outside it,
    // and the box's own cost-to-targets inside it.
    auto heuristic = [&](int x, int y, int l) {
        float h = q.heuristicWeight * pitch *
                  octile(max(0, max(q.tx0 - x, x - q.tx1)), max(0, max(q.ty0 - y, y - q.ty1)));
        if (q.bx1 >= q.bx0) {
            const int bdx = max(0, max(q.bx0 - x, x - q.bx1)), bdy = max(0, max(q.by0 - y, y - q.by1));
            if (bdx > 0 || bdy > 0) {
                h = fmaxf(h, pitch * octile(bdx, bdy) + q.boundCost);
            } else {
                h = fmaxf(h, q.boundDist[(l * q.bh + (y - q.by0)) * q.bw + (x - q.bx0)]);
            }
        }
        return h;
    };
    auto bestCost = [&]() { return CostOf(*reinterpret_cast<volatile unsigned long long*>(&sBest)); };

    // --- Goals and sources ---------------------------------------------------
    // A cell is listed for round r at most once: nextStamp[c] == r marks it.
    for (uint32_t i = tid; i < q.targetCount; i += kBlock) sc.goalStamp[q.targets[i]] = q.generation;
    __syncthreads();
    for (uint32_t i = tid; i < q.sourceCount; i += kBlock) {
        const uint32_t s = q.sources[i];
        const int l = static_cast<int>(s / g.stride);
        const uint32_t planar = s - static_cast<uint32_t>(l) * g.stride;
        const int x = static_cast<int>(planar % nx), y = static_cast<int>(planar / nx);
        if (!((g.allowed >> l) & 1u) || x < q.wx0 || x > q.wx1 || y < q.wy0 || y > q.wy1) continue;
        if (atomicExch(&sc.nextStamp[s], 1u) == 1u) continue; // listed twice
        sc.label[s] = Label(0.0f, kNone);
        sc.touched[atomicAdd(&sTouched, 1u)] = s;
        if (sc.goalStamp[s] == q.generation) {
            atomicMin(&sBest, Label(0.0f, s));
            continue;
        }
        sc.list[0][atomicAdd(&sCount[0], 1u)] = s;
        atomicMin(&sMinStart, __float_as_uint(heuristic(x, y, l)));
    }
    __syncthreads();
    if (tid == 0) sThreshold = __uint_as_float(sMinStart) + g.delta;
    __syncthreads();

    // --- Wavefront rounds --------------------------------------------------
    // Each frontier cell is expanded by a group of kGroup = 8 threads, one per
    // step direction (each also takes one via target): a warp's loads for 4
    // cells' 32 neighbours then touch about a dozen cache lines instead of 32.
    constexpr int kDx[8] = {1, 1, 0, -1, -1, -1, 0, 1};
    constexpr int kDy[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    const int dir = tid & (kGroup - 1);
    const int dx = kDx[dir], dy = kDy[dir];
    const int stepOffset = dy * nx + dx;
    const float stepLength = pitch * ((dir & 1) ? 1.41421356f : 1.0f);
    const int net = q.net;
    const bool strict = q.strict != 0;
    const float pf = q.presentFactor;
    uint32_t expansions = 0;
    while (true) {
        const int cur = sCur, nxt = sNext, far = sFar;
        const uint32_t count = sCount[cur];
        const float threshold = sThreshold;
        const uint32_t nextTag = sRound + 1, band = sBand;
        const uint32_t* curList = sc.list[cur];
        uint32_t* nextList = sc.list[nxt];
        uint32_t* farList = sc.list[far];

        // Phase 1, a thread per cell: drop cells that cannot beat the best
        // goal, park those beyond the band in the far list (re-scanned often,
        // so this must stay cheap) and compact the rest for expansion.
        for (uint32_t i = tid; i < count; i += kBlock) {
            const uint32_t s = curList[i];
            const int l = static_cast<int>(s / g.stride);
            const uint32_t planar = s - static_cast<uint32_t>(l) * g.stride;
            const float f = CostOf(LoadLabel(&sc.label[s])) +
                            heuristic(static_cast<int>(planar % nx), static_cast<int>(planar / nx), l);
            if (f >= fminf(bestCost(), kUnreachableCost)) continue; // cannot beat the best goal, or cannot reach one
            if (f > threshold) {
                if (atomicExch(&sc.farStamp[s], band) != band) {
                    farList[atomicAdd(&sCount[far], 1u)] = s;
                    atomicMin(&sMinFar, __float_as_uint(f));
                }
                continue;
            }
            sc.expand[atomicAdd(&sExpandCount, 1u)] = s;
        }
        __syncthreads();
        const uint32_t expandCount = sExpandCount;
        if (tid == 0) expansions += expandCount;

        // Phase 2, a group of threads per cell: expand.
        for (uint32_t i = tid / kGroup; i < expandCount; i += kBlock / kGroup) {
            const uint32_t s = sc.expand[i];
            const int l = static_cast<int>(s / g.stride);
            const uint32_t planar = s - static_cast<uint32_t>(l) * g.stride;
            const int x = static_cast<int>(planar % nx), y = static_cast<int>(planar / nx);
            const unsigned long long v = LoadLabel(&sc.label[s]);
            const float gs = CostOf(v);

            // This lane's planar neighbour and via target: issue all loads at once.
            const int x2 = x + dx, y2 = y + dy;
            bool okStep = x2 >= q.wx0 && y2 >= q.wy0 && x2 <= q.wx1 && y2 <= q.wy1;
            const uint32_t nStep = s + static_cast<uint32_t>(stepOffset);
            // Only cells in the targets' bounding box can be goals.
            const bool nearGoal = x + 1 >= q.tx0 && x - 1 <= q.tx1 && y + 1 >= q.ty0 && y - 1 <= q.ty1;
            const int32_t viaOwner = r.viaOwner[planar];
            const uint16_t viaCongestion = r.viaUsage[planar];
            const uint32_t otherLayers = g.allowed & ~(1u << l);
            const bool viaSiteOk = (viaOwner == 0 || viaOwner == net) && !(strict && viaCongestion > 0);
            const uint32_t l2 = __fns(otherLayers, 0, dir + 1); // dir-th other allowed layer
            bool okVia = viaSiteOk && l2 < 32u;
            const uint32_t nVia = planar + l2 * g.stride;
            const int2 cellStep = okStep ? r.cell[nStep] : make_int2(-1, 0);
            const uint32_t congestion = okStep ? r.congestion[nStep] : 0u;
            const uint32_t goalStep = (okStep && nearGoal) ? sc.goalStamp[nStep] : 0u;
            const int2 cellVia = okVia ? r.cell[nVia] : make_int2(-1, 0);
            const uint32_t goalVia = (okVia && nearGoal) ? sc.goalStamp[nVia] : 0u;

            // Direction we arrived in (within this layer), for the bend cost.
            int incoming = -1;
            const uint32_t parent = static_cast<uint32_t>(v);
            if (parent != kNone && parent / g.stride == static_cast<uint32_t>(l)) {
                const uint32_t pp = parent - static_cast<uint32_t>(l) * g.stride;
                incoming = StepIndex(x - static_cast<int>(pp % nx), y - static_cast<int>(pp / nx));
            }

            // Costs; drop illegal moves and ones that cannot beat the best goal.
            const float best = fminf(bestCost(), kUnreachableCost); // a heuristic that large: walled in
            auto passable = [&](int2 c) { return c.x == 0 || c.x == net || c.y == net; };
            const uint32_t use = congestion & 0xFFFFu;
            float gStep = 0.0f;
            okStep = okStep && passable(cellStep) && !(strict && use > 0);
            if (okStep) {
                const float hist = static_cast<float>(congestion >> 16) * (1.0f / kHistoryScale);
                float cost = stepLength * g.dirFactor[l][dir] * (1.0f + hist) * (1.0f + pf * static_cast<float>(use));
                if (incoming >= 0 && incoming != dir) {
                    const int turn = abs(incoming - dir);
                    cost += g.bendCost * static_cast<float>(min(turn, 8 - turn));
                }
                gStep = gs + cost;
                okStep = gStep + heuristic(x2, y2, l) < best;
            }
            const float gVia = gs + g.viaCost * (1.0f + pf * static_cast<float>(viaCongestion));
            okVia = okVia && passable(cellVia) && gVia + heuristic(x, y, static_cast<int>(l2)) < best;

            // Label updates, then their consequences.
            auto settle = [&](uint32_t n, float ng, unsigned long long old, uint32_t goalStamp) {
                if (Label(ng, s) >= old) return;
                if (old == kInfLabel) sc.touched[atomicAdd(&sTouched, 1u)] = n;
                if (goalStamp == q.generation) {
                    atomicMin(&sBest, Label(ng, n)); // goals end paths: never expanded
                    return;
                }
                if ((old == kInfLabel || ng < CostOf(old)) && atomicExch(&sc.nextStamp[n], nextTag) != nextTag) {
                    nextList[atomicAdd(&sCount[nxt], 1u)] = n;
                }
            };
            const unsigned long long oldStep = okStep ? atomicMin(&sc.label[nStep], Label(gStep, s)) : 0ull;
            const unsigned long long oldVia = okVia ? atomicMin(&sc.label[nVia], Label(gVia, s)) : 0ull;
            if (okStep) settle(nStep, gStep, oldStep, goalStep);
            if (okVia) settle(nVia, gVia, oldVia, goalVia);

            // Boards with more than 9 allowed layers: the remaining via targets.
            if (viaSiteOk && gVia < best) {
                for (int k = dir + kGroup;; k += kGroup) {
                    const uint32_t lk = __fns(otherLayers, 0, k + 1);
                    if (lk >= 32u) break;
                    const uint32_t n = planar + lk * g.stride;
                    if (gVia + heuristic(x, y, static_cast<int>(lk)) >= best || !passable(r.cell[n])) continue;
                    settle(n, gVia, atomicMin(&sc.label[n], Label(gVia, s)), nearGoal ? sc.goalStamp[n] : 0u);
                }
            }
        }
        __syncthreads();
        if (tid == 0) {
            ++sRound;
            sExpandCount = 0;
            sCount[cur] = 0;
            sCur = nxt;
            sNext = cur;
            if (sCount[nxt] == 0) {
                // Near lists are empty: move the band to the cheapest waiting cell.
                const float minFar = __uint_as_float(sMinFar);
                if (sCount[far] == 0 || !(minFar < CostOf(sBest))) {
                    sDone = 1;
                } else {
                    sCur = far;
                    sFar = nxt;
                    sThreshold = minFar + g.delta;
                    sMinFar = kInfBits;
                    ++sBand;
                }
            }
        }
        __syncthreads();
        if (sDone) break;
    }
    atomicAdd(&sExpansions, expansions);
    __syncthreads();

    // --- Path ----------------------------------------------------------------
    // Traced backwards into a frontier list, which is no longer needed.
    uint32_t* pathBuf = sc.list[0];
    if (tid == 0) {
        const unsigned long long best = sBest;
        uint32_t length = 0, overflow = 0;
        if (best != kNoGoal) {
            for (uint32_t c = static_cast<uint32_t>(best); c != kNone;
                 c = static_cast<uint32_t>(LoadLabel(&sc.label[c]))) {
                if (length >= sc.capacity) { // cannot happen with positive costs; never loop forever
                    overflow = 1;
                    break;
                }
                pathBuf[length++] = c;
            }
        }
        sLength = length;
        sOverflow = overflow;
        QueryResult result;
        result.found = (best != kNoGoal && !overflow) ? 1u : 0u;
        result.length = length;
        result.expansions = sExpansions;
        result.rounds = sRound - 1;
        result.overflow = overflow;
        result.cost = best != kNoGoal ? CostOf(best) : 0.0f;
        result.cycles = static_cast<unsigned long long>(clock64() - startClock);
        results[blockIdx.x] = result;
    }
    __syncthreads();
    const uint32_t length = sLength;
    if (!sOverflow && length <= q.outCapacity) {
        for (uint32_t i = tid; i < length; i += kBlock) q.outPath[i] = pathBuf[length - 1 - i];
    }
    // Leave the scratch clean for the next search.
    for (uint32_t i = tid; i < sTouched; i += kBlock) {
        const uint32_t c = sc.touched[i];
        sc.label[c] = kInfLabel;
        sc.nextStamp[c] = 0;
        sc.farStamp[c] = 0;
    }
}

/** dst[index[i] * stride] = value[i]. */
__global__ void ScatterKernel(uint16_t* dst, uint32_t stride, const uint32_t* __restrict__ index,
                              const uint16_t* __restrict__ value, uint32_t count)
{
    const uint32_t i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < count) dst[static_cast<size_t>(index[i]) * stride] = value[i];
}

std::string CudaMessage(const char* what, cudaError_t e)
{
    return std::string(what) + ": " + cudaGetErrorString(e);
}

class CudaSearch final : public PathSearch {
public:
    CudaSearch(const RoutingGrid& grid, const RoutingSettings& settings)
        : m_grid(grid), m_settings(settings), m_cpu(grid, settings)
    {
    }

    ~CudaSearch() override
    {
        if (std::getenv("AUTOROUTER_CUDA_STATS") && m_searches > 0) {
            int clockKHz = 1;
            cudaDeviceGetAttribute(&clockKHz, cudaDevAttrClockRate, 0);
            std::fprintf(stderr,
                         "cuda: %d slots, %llu searches in %llu launches (%.1f per launch), %.0f rounds per search, "
                         "%.0f expansions per round, delta %.2f mm\n",
                         m_slots, ULL(m_searches), ULL(m_launches), double(m_searches) / double(std::max<uint64_t>(1, m_launches)),
                         double(m_rounds) / double(m_searches), double(m_expansions) / double(std::max<uint64_t>(1, m_rounds)),
                         m_params.delta);
            std::fprintf(stderr, "cuda: %.0f ms launch-to-sync, %.0f ms of SM time summed over blocks (%.0f cycles per round)\n",
                         m_kernelMs, double(m_cycles) / clockKHz, double(m_cycles) / double(std::max<uint64_t>(1, m_rounds)));
        }
        if (m_stream) cudaStreamSynchronize(m_stream);
        for (void* p : m_device) cudaFree(p);
        for (void* p : m_pinned) cudaFreeHost(p);
        if (m_stream) cudaStreamDestroy(m_stream);
    }

    bool Init(std::string& error);

    const char* Name() const override { return "cuda"; }
    int BatchSize() const override { return m_slots; }

    bool FindPath(int net, const std::vector<uint32_t>& sources, const std::vector<uint32_t>& targets,
                  const SearchCosts& costs, std::vector<uint32_t>& path) override
    {
        std::vector<SearchRequest> one(1);
        one[0].net = net;
        one[0].sources = &sources;
        one[0].targets = &targets;
        one[0].costs = costs;
        FindPaths(one);
        path.swap(one[0].path);
        return one[0].found;
    }

    void FindPaths(std::vector<SearchRequest>& requests) override
    {
        std::vector<SearchRequest*> gpu;
        for (SearchRequest& r : requests) {
            r.found = false;
            r.path.clear();
            r.expansions = 0;
            if (r.sources->empty() || r.targets->empty()) continue;
            // Strict searches in a walled-in region are settled on the CPU cheaply.
            if (!m_broken && r.costs.strict && m_cpu.ProvenUnreachable(r.net, *r.sources, *r.targets, r.costs)) continue;
            gpu.push_back(&r);
        }
        if (!gpu.empty() && m_scratch.size() < std::min(gpu.size(), static_cast<size_t>(m_slots))) {
            // More slots: if memory runs out, make do with those there are.
            std::string error;
            if (!AddSlots(std::min(gpu.size(), static_cast<size_t>(m_slots)), error)) {
                cudaGetLastError(); // clear the allocation error
                m_slots = static_cast<int>(m_scratch.size());
            }
        }
        for (size_t first = 0; first < gpu.size() && !m_broken; first += m_slots) {
            const size_t count = std::min(gpu.size() - first, static_cast<size_t>(m_slots));
            if (!Launch(gpu.data() + first, count)) m_broken = true;
        }
        if (m_broken) {
            // A CUDA failure mid-run: finish on the CPU rather than fail the route.
            for (SearchRequest* r : gpu) {
                const uint64_t before = m_cpu.Expansions();
                r->found = m_cpu.FindPath(r->net, *r->sources, *r->targets, r->costs, r->path);
                r->expansions = m_cpu.Expansions() - before;
            }
        }
    }

    void CongestionChanged(int ruleSet, const std::vector<uint32_t>& cells,
                           const std::vector<uint32_t>& viaCells) override
    {
        if (m_fullDirty[ruleSet]) return;
        auto& dirty = m_dirty[ruleSet];
        auto& viaDirty = m_viaDirty[ruleSet];
        dirty.insert(dirty.end(), cells.begin(), cells.end());
        viaDirty.insert(viaDirty.end(), viaCells.begin(), viaCells.end());
        // Past this many entries a full copy is cheaper than gathering.
        if (dirty.size() + viaDirty.size() > m_grid.CellCount() / 8) {
            m_fullDirty[ruleSet] = 1;
            dirty.clear();
            viaDirty.clear();
        }
    }

    // History is packed into every rule set's congestion map: recopy them all.
    void HistoryChanged() override { m_fullDirty.assign(m_fullDirty.size(), 1); }
    uint64_t Expansions() const override { return m_expansions + m_cpu.Expansions(); }
    uint64_t ProbeRejections() const override { return m_cpu.ProbeRejections(); }

private:
    static unsigned long long ULL(uint64_t v) { return static_cast<unsigned long long>(v); }

    /** Runs up to m_slots searches in one kernel launch. False on a CUDA error. */
    bool Launch(SearchRequest* const* requests, size_t count);
    bool Upload(const SearchCosts& costs);
    /** Allocates search slots up to `wanted` (at most m_slots). */
    bool AddSlots(size_t wanted, std::string& error);

    template <typename T>
    bool DeviceAlloc(T*& ptr, size_t count, std::string& error)
    {
        void* p = nullptr;
        const cudaError_t e = cudaMalloc(&p, std::max<size_t>(1, count) * sizeof(T));
        if (e != cudaSuccess) {
            error = CudaMessage("cudaMalloc", e);
            return false;
        }
        m_device.push_back(p);
        ptr = static_cast<T*>(p);
        return true;
    }

    /** Grows a mapped, pinned host buffer (contents are not kept). */
    template <typename T>
    bool EnsurePinned(T*& host, T*& device, size_t& capacity, size_t needed)
    {
        if (needed <= capacity && host) return true;
        if (host) {
            cudaFreeHost(host);
            m_pinned.erase(std::find(m_pinned.begin(), m_pinned.end(), static_cast<void*>(host)));
            host = device = nullptr;
        }
        const size_t count = std::max<size_t>({needed, 2 * capacity, 4096});
        capacity = 0;
        void* p = nullptr;
        if (cudaHostAlloc(&p, count * sizeof(T), cudaHostAllocMapped) != cudaSuccess) return false;
        void* d = nullptr;
        if (cudaHostGetDevicePointer(&d, p, 0) != cudaSuccess) {
            cudaFreeHost(p);
            return false;
        }
        m_pinned.push_back(p);
        host = static_cast<T*>(p);
        device = static_cast<T*>(d);
        capacity = count;
        return true;
    }

    void LaunchKernel(int blocks)
    {
        SearchKernel<<<blocks, kBlock, 0, m_stream>>>(m_params, d_ruleSets, d_scratch, d_queries, d_results);
    }

    const RoutingGrid& m_grid;
    RoutingSettings m_settings;
    AStarSearch m_cpu; // enclosure probes, and the fallback after a CUDA error

    cudaStream_t m_stream = nullptr;
    std::vector<void*> m_device; // freed on destruction
    std::vector<void*> m_pinned;

    GridParams m_params{};
    std::vector<RuleSetParams> m_ruleSets; // device pointers
    RuleSetParams* d_ruleSets = nullptr;
    int m_slots = 0;                       // concurrent searches (one scratch set each)
    std::vector<ScratchParams> m_scratch;  // device pointers, per slot
    ScratchParams* d_scratch = nullptr;

    // Mapped host memory: the kernel reads queries and writes results and paths directly.
    QueryParams *h_queries = nullptr, *d_queries = nullptr;
    QueryResult *h_results = nullptr, *d_results = nullptr;
    uint32_t *h_cells = nullptr, *d_cells = nullptr; // all requests' sources and targets
    uint32_t *h_paths = nullptr, *d_paths = nullptr; // m_slots regions of m_slotPath cells
    uint32_t *h_dirtyIndex = nullptr, *d_dirtyIndex = nullptr;
    uint16_t *h_dirtyValue = nullptr, *d_dirtyValue = nullptr;
    // Target bounds' box maps: staged in pinned memory, copied to the device (read per heuristic).
    float *h_bounds = nullptr, *d_boundsMapped = nullptr, *d_bounds = nullptr;
    size_t m_boundCapacity = 0, m_boundDeviceCapacity = 0;
    size_t m_cellCapacity = 0, m_pathCapacity = 0, m_slotPath = 0;
    size_t m_dirtyIndexCapacity = 0, m_dirtyValueCapacity = 0;

    // Host-side record of what the device copy of the congestion maps is missing.
    std::vector<std::vector<uint32_t>> m_dirty, m_viaDirty;
    std::vector<char> m_fullDirty;
    std::vector<uint32_t> m_pack; // staging for full congestion copies

    uint32_t m_generation = 0;
    bool m_broken = false;
    // Diagnostics.
    uint64_t m_expansions = 0, m_searches = 0, m_launches = 0, m_rounds = 0, m_cycles = 0;
    double m_kernelMs = 0.0;
};

bool CudaSearch::Init(std::string& error)
{
    const RoutingGrid& grid = m_grid;
    const size_t cells = grid.CellCount(), planar = grid.PlanarCount();
    const int k = grid.RuleSetCount();
    if (grid.Layers() > kMaxLayers) {
        error = "more than " + std::to_string(kMaxLayers) + " copper layers";
        return false;
    }
    if (cells == 0 || cells >= kNone) {
        error = "grid too large for 32-bit cell indices";
        return false;
    }

    int device = 0;
    cudaDeviceProp prop{};
    cudaError_t e = cudaGetDevice(&device);
    if (e == cudaSuccess) e = cudaGetDeviceProperties(&prop, device);
    if (e != cudaSuccess) {
        error = CudaMessage("cudaGetDeviceProperties", e);
        return false;
    }

    // Device memory: fixed maps and congestion maps, then as many search
    // slots (one scratch set each) as there are SMs and memory allows.
    const size_t fixedBytes = k * (cells * (sizeof(int2) + sizeof(uint32_t)) + planar * 6); // per rule set
    const size_t slotBytes = cells * (sizeof(unsigned long long) + 8 * sizeof(uint32_t));
    size_t freeBytes = 0, totalBytes = 0;
    if ((e = cudaMemGetInfo(&freeBytes, &totalBytes)) != cudaSuccess) {
        error = CudaMessage("cudaMemGetInfo", e);
        return false;
    }
    const size_t budget = freeBytes / 10 * 7;
    if (fixedBytes + slotBytes > budget) {
        error = "needs " + std::to_string((fixedBytes + slotBytes) >> 20) + " MB of GPU memory, " +
                std::to_string(freeBytes >> 20) + " MB free";
        return false;
    }
    m_slots = static_cast<int>(std::min<size_t>({static_cast<size_t>(prop.multiProcessorCount), 128,
                                                 (budget - fixedBytes) / slotBytes}));
    if (const char* env = std::getenv("AUTOROUTER_CUDA_SLOTS")) m_slots = std::max(1, std::min(m_slots, std::atoi(env)));

    if ((e = cudaStreamCreateWithFlags(&m_stream, cudaStreamNonBlocking)) != cudaSuccess) {
        error = CudaMessage("cudaStreamCreate", e);
        return false;
    }

    auto upload = [&](void* dst, const void* src, size_t size) {
        const cudaError_t err = cudaMemcpy(dst, src, size, cudaMemcpyHostToDevice);
        if (err != cudaSuccess) error = CudaMessage("cudaMemcpy", err);
        return err == cudaSuccess;
    };
    auto fill = [&](void* dst, int value, size_t size) {
        const cudaError_t err = cudaMemset(dst, value, size);
        if (err != cudaSuccess) error = CudaMessage("cudaMemset", err);
        return err == cudaSuccess;
    };

    std::vector<int2> packedCells(cells);
    for (int rs = 0; rs < k; ++rs) {
        const std::vector<int32_t>& owner = grid.TrackOwner(rs);
        const std::vector<int32_t>& padNet = grid.PadNet(rs);
        for (size_t i = 0; i < cells; ++i) packedCells[i] = make_int2(owner[i], padNet[i]);
        int2* cell = nullptr;
        uint32_t* congestion = nullptr;
        int32_t* viaOwner = nullptr;
        uint16_t* viaUsage = nullptr;
        if (!DeviceAlloc(cell, cells, error) || !upload(cell, packedCells.data(), cells * sizeof(int2)) ||
            !DeviceAlloc(congestion, cells, error) || !fill(congestion, 0, cells * sizeof(uint32_t)) ||
            !DeviceAlloc(viaOwner, planar, error) ||
            !upload(viaOwner, grid.ViaOwner(rs).data(), planar * sizeof(int32_t)) ||
            !DeviceAlloc(viaUsage, planar, error) || !fill(viaUsage, 0, planar * sizeof(uint16_t))) {
            return false;
        }
        m_ruleSets.push_back({cell, congestion, viaOwner, viaUsage});
    }
    if (!DeviceAlloc(d_ruleSets, m_ruleSets.size(), error) ||
        !upload(d_ruleSets, m_ruleSets.data(), m_ruleSets.size() * sizeof(RuleSetParams))) {
        return false;
    }

    // Slots are allocated as batches first need them (most stay small).
    if (!DeviceAlloc(d_scratch, m_slots, error) || !AddSlots(1, error)) return false;

    size_t queryCapacity = 0, resultCapacity = 0;
    m_slotPath = std::min<size_t>(cells, size_t(1) << 16);
    if (!EnsurePinned(h_queries, d_queries, queryCapacity, m_slots) ||
        !EnsurePinned(h_results, d_results, resultCapacity, m_slots) ||
        !EnsurePinned(h_paths, d_paths, m_pathCapacity, m_slotPath * m_slots)) {
        error = "could not allocate pinned host memory";
        return false;
    }

    GridParams& p = m_params;
    p.nx = grid.Width();
    p.ny = grid.Height();
    p.nl = grid.Layers();
    p.stride = static_cast<uint32_t>(planar);
    p.pitch = static_cast<float>(grid.Pitch());
    // Only layers that exist: the kernel enumerates via targets from this mask.
    const uint32_t existing = p.nl >= 32 ? ~0u : ((1u << p.nl) - 1u);
    p.allowed = static_cast<uint32_t>(grid.AllowedLayers()) & existing;
    // Zero-cost vias would allow parent cycles between equal labels.
    p.viaCost = std::max(1e-3f, static_cast<float>(m_settings.via_cost));
    p.bendCost = static_cast<float>(std::max(0.0, m_settings.bend_cost));
    // Band width: wide enough to keep a block busy, narrow enough to stay close to best-first order.
    double deltaPitches = 32.0;
    if (const char* env = std::getenv("AUTOROUTER_CUDA_DELTA")) deltaPitches = std::max(0.5, std::atof(env));
    p.delta = static_cast<float>(deltaPitches * grid.Pitch());
    const auto factors = DirectionFactors(grid, m_settings);
    for (int l = 0; l < grid.Layers(); ++l)
        for (int d = 0; d < 8; ++d) p.dirFactor[l][d] = factors[l][d];

    m_dirty.assign(k, {});
    m_viaDirty.assign(k, {});
    m_fullDirty.assign(k, 1);
    return true;
}

bool CudaSearch::AddSlots(size_t wanted, std::string& error)
{
    const size_t cells = m_grid.CellCount();
    while (m_scratch.size() < wanted) {
        ScratchParams s{};
        s.capacity = static_cast<uint32_t>(cells);
        auto fill = [&](void* dst, int value, size_t size) {
            const cudaError_t err = cudaMemset(dst, value, size);
            if (err != cudaSuccess) error = CudaMessage("cudaMemset", err);
            return err == cudaSuccess;
        };
        if (!DeviceAlloc(s.label, cells, error) || !fill(s.label, 0xFF, cells * sizeof(unsigned long long)) ||
            !DeviceAlloc(s.nextStamp, cells, error) || !fill(s.nextStamp, 0, cells * sizeof(uint32_t)) ||
            !DeviceAlloc(s.farStamp, cells, error) || !fill(s.farStamp, 0, cells * sizeof(uint32_t)) ||
            !DeviceAlloc(s.goalStamp, cells, error) || !fill(s.goalStamp, 0, cells * sizeof(uint32_t)) ||
            !DeviceAlloc(s.list[0], cells, error) || !DeviceAlloc(s.list[1], cells, error) ||
            !DeviceAlloc(s.list[2], cells, error) || !DeviceAlloc(s.touched, cells, error) ||
            !DeviceAlloc(s.expand, cells, error)) {
            return false;
        }
        const cudaError_t e = cudaMemcpy(d_scratch + m_scratch.size(), &s, sizeof(ScratchParams),
                                         cudaMemcpyHostToDevice);
        if (e != cudaSuccess) {
            error = CudaMessage("cudaMemcpy", e);
            return false;
        }
        m_scratch.push_back(s);
    }
    return true;
}

bool CudaSearch::Upload(const SearchCosts& costs)
{
    const size_t cells = m_grid.CellCount(), planar = m_grid.PlanarCount();
    const int k = costs.ruleSet;
    const RuleSetParams& rs = m_ruleSets[k];
    if (m_fullDirty[k]) {
        m_pack.resize(cells);
        for (size_t i = 0; i < cells; ++i) {
            const float h = std::min(costs.history[i] * kHistoryScale, 65535.0f);
            m_pack[i] = costs.usage[i] | static_cast<uint32_t>(h + 0.5f) << 16;
        }
        if (cudaMemcpy(rs.congestion, m_pack.data(), cells * sizeof(uint32_t), cudaMemcpyHostToDevice) !=
                cudaSuccess ||
            cudaMemcpyAsync(rs.viaUsage, costs.viaUsage, planar * sizeof(uint16_t), cudaMemcpyHostToDevice,
                            m_stream) != cudaSuccess) {
            return false;
        }
        m_fullDirty[k] = 0;
        m_dirty[k].clear();
        m_viaDirty[k].clear();
        return true;
    }

    // Gather the changed entries' current values and scatter them on the device.
    // (Called once per launch, after the previous launch has finished with the staging buffers.)
    const auto& dirty = m_dirty[k];
    const auto& viaDirty = m_viaDirty[k];
    const size_t total = dirty.size() + viaDirty.size();
    if (total == 0) return true;
    if (!EnsurePinned(h_dirtyIndex, d_dirtyIndex, m_dirtyIndexCapacity, total) ||
        !EnsurePinned(h_dirtyValue, d_dirtyValue, m_dirtyValueCapacity, total)) {
        return false;
    }
    for (size_t i = 0; i < dirty.size(); ++i) {
        h_dirtyIndex[i] = dirty[i];
        h_dirtyValue[i] = costs.usage[dirty[i]];
    }
    for (size_t i = 0; i < viaDirty.size(); ++i) {
        h_dirtyIndex[dirty.size() + i] = viaDirty[i];
        h_dirtyValue[dirty.size() + i] = costs.viaUsage[viaDirty[i]];
    }
    constexpr int kScatterBlock = 256;
    if (!dirty.empty()) {
        const uint32_t n = static_cast<uint32_t>(dirty.size());
        // The usage count is the low half of each little-endian congestion word.
        ScatterKernel<<<(n + kScatterBlock - 1) / kScatterBlock, kScatterBlock, 0, m_stream>>>(
            reinterpret_cast<uint16_t*>(rs.congestion), 2, d_dirtyIndex, d_dirtyValue, n);
    }
    if (!viaDirty.empty()) {
        const uint32_t n = static_cast<uint32_t>(viaDirty.size());
        ScatterKernel<<<(n + kScatterBlock - 1) / kScatterBlock, kScatterBlock, 0, m_stream>>>(
            rs.viaUsage, 1, d_dirtyIndex + dirty.size(), d_dirtyValue + dirty.size(), n);
    }
    m_dirty[k].clear();
    m_viaDirty[k].clear();
    // The staging buffers are reused by the next rule set's upload: wait for this scatter.
    return cudaGetLastError() == cudaSuccess && cudaStreamSynchronize(m_stream) == cudaSuccess;
}

bool CudaSearch::Launch(SearchRequest* const* requests, size_t count)
{
    // Bring the device's congestion maps up to date for every rule set involved.
    std::vector<char> uploaded(m_ruleSets.size(), 0);
    for (size_t i = 0; i < count; ++i) {
        const int k = requests[i]->costs.ruleSet;
        if (uploaded[k]) continue;
        uploaded[k] = 1;
        if (!Upload(requests[i]->costs)) return false;
    }

    size_t totalCells = 0;
    for (size_t i = 0; i < count; ++i) totalCells += requests[i]->sources->size() + requests[i]->targets->size();
    if (!EnsurePinned(h_cells, d_cells, m_cellCapacity, totalCells)) return false;

    // Target bounds' box maps, to device memory.
    auto boundSize = [&](const SearchCosts& c) -> size_t {
        if (c.boundX1 < c.boundX0 || !c.boundDist) return 0;
        return static_cast<size_t>(c.boundX1 - c.boundX0 + 1) * static_cast<size_t>(c.boundY1 - c.boundY0 + 1) *
               static_cast<size_t>(m_grid.Layers());
    };
    size_t totalBounds = 0;
    for (size_t i = 0; i < count; ++i) totalBounds += boundSize(requests[i]->costs);
    if (totalBounds > 0) {
        if (!EnsurePinned(h_bounds, d_boundsMapped, m_boundCapacity, totalBounds)) return false;
        if (totalBounds > m_boundDeviceCapacity) {
            if (d_bounds) {
                cudaFree(d_bounds);
                m_device.erase(std::find(m_device.begin(), m_device.end(), static_cast<void*>(d_bounds)));
                d_bounds = nullptr;
            }
            m_boundDeviceCapacity = 0;
            const size_t capacity = std::max<size_t>(totalBounds, 1 << 18);
            std::string error;
            if (!DeviceAlloc(d_bounds, capacity, error)) return false;
            m_boundDeviceCapacity = capacity;
        }
        size_t at = 0;
        for (size_t i = 0; i < count; ++i) {
            const size_t n = boundSize(requests[i]->costs);
            std::memcpy(h_bounds + at, requests[i]->costs.boundDist, n * sizeof(float));
            at += n;
        }
        if (cudaMemcpyAsync(d_bounds, h_bounds, totalBounds * sizeof(float), cudaMemcpyHostToDevice, m_stream) !=
            cudaSuccess) {
            return false;
        }
    }

    if (++m_generation == 0) { // goal stamps wrapped: clear them
        for (const ScratchParams& s : m_scratch) {
            if (cudaMemsetAsync(s.goalStamp, 0, m_grid.CellCount() * sizeof(uint32_t), m_stream) != cudaSuccess)
                return false;
        }
        m_generation = 1;
    }

    size_t offset = 0, boundOffset = 0;
    for (size_t i = 0; i < count; ++i) {
        const SearchRequest& r = *requests[i];
        const SearchCosts& costs = r.costs;
        QueryParams& q = h_queries[i];
        q.net = r.net;
        q.strict = costs.strict ? 1 : 0;
        q.ruleSet = costs.ruleSet;
        q.presentFactor = costs.presentFactor;
        q.heuristicWeight = std::max(1.0f, costs.heuristicWeight);
        q.bx0 = costs.boundX0;
        q.by0 = costs.boundY0;
        q.bx1 = costs.boundX1;
        q.by1 = costs.boundY1;
        q.boundCost = costs.boundCost;
        q.boundDist = nullptr;
        q.bw = q.bh = 0;
        if (const size_t n = boundSize(costs)) {
            q.boundDist = d_bounds + boundOffset;
            q.bw = costs.boundX1 - costs.boundX0 + 1;
            q.bh = costs.boundY1 - costs.boundY0 + 1;
            boundOffset += n;
        } else {
            q.bx1 = q.bx0 - 1; // no map: no bound
        }
        q.wx0 = std::max(0, costs.windowX0);
        q.wy0 = std::max(0, costs.windowY0);
        q.wx1 = std::min(m_grid.Width() - 1, costs.windowX1);
        q.wy1 = std::min(m_grid.Height() - 1, costs.windowY1);
        q.tx0 = m_grid.Width();
        q.ty0 = m_grid.Height();
        q.tx1 = q.ty1 = -1;
        for (uint32_t t : *r.targets) {
            const int x = m_grid.XOf(t), y = m_grid.YOf(t);
            q.tx0 = std::min(q.tx0, x);
            q.tx1 = std::max(q.tx1, x);
            q.ty0 = std::min(q.ty0, y);
            q.ty1 = std::max(q.ty1, y);
        }
        q.generation = m_generation;
        std::memcpy(h_cells + offset, r.sources->data(), r.sources->size() * sizeof(uint32_t));
        q.sources = d_cells + offset;
        q.sourceCount = static_cast<uint32_t>(r.sources->size());
        offset += r.sources->size();
        std::memcpy(h_cells + offset, r.targets->data(), r.targets->size() * sizeof(uint32_t));
        q.targets = d_cells + offset;
        q.targetCount = static_cast<uint32_t>(r.targets->size());
        offset += r.targets->size();
        q.outPath = d_paths + i * m_slotPath;
        q.outCapacity = static_cast<uint32_t>(m_slotPath);
    }

    const auto start = std::chrono::steady_clock::now();
    LaunchKernel(static_cast<int>(count));
    if (cudaGetLastError() != cudaSuccess || cudaStreamSynchronize(m_stream) != cudaSuccess) return false;
    m_kernelMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    ++m_launches;

    for (size_t i = 0; i < count; ++i) {
        SearchRequest& r = *requests[i];
        const QueryResult& res = h_results[i];
        m_expansions += res.expansions;
        m_rounds += res.rounds;
        m_cycles += res.cycles;
        ++m_searches;
        r.expansions = res.expansions;
        if (!res.found) continue;
        if (res.length <= m_slotPath) {
            const uint32_t* out = h_paths + i * m_slotPath;
            r.path.assign(out, out + res.length);
        } else {
            // Longer than the mapped buffer: copy the reversed trace from the slot's scratch.
            r.path.resize(res.length);
            if (cudaMemcpy(r.path.data(), m_scratch[i].list[0], res.length * sizeof(uint32_t),
                           cudaMemcpyDeviceToHost) != cudaSuccess) {
                return false;
            }
            std::reverse(r.path.begin(), r.path.end());
        }
        r.found = true;
    }
    return true;
}

} // namespace

std::unique_ptr<PathSearch> CreateCudaSearch(const RoutingGrid& grid, const RoutingSettings& settings,
                                             std::string& error)
{
    std::string device;
    if (!QueryCudaDevice(device)) {
        error = device;
        return nullptr;
    }
    auto search = std::make_unique<CudaSearch>(grid, settings);
    if (!search->Init(error)) return nullptr;
    return search;
}

bool QueryCudaDevice(std::string& description)
{
    int count = 0;
    const cudaError_t e = cudaGetDeviceCount(&count);
    if (e != cudaSuccess || count == 0) {
        description = e != cudaSuccess ? CudaMessage("no CUDA device", e) : "no CUDA device";
        return false;
    }
    int device = 0;
    cudaDeviceProp prop{};
    if (cudaGetDevice(&device) != cudaSuccess || cudaGetDeviceProperties(&prop, device) != cudaSuccess) {
        description = "cannot query the CUDA device";
        return false;
    }
    if (!prop.canMapHostMemory) {
        description = std::string(prop.name) + " cannot map host memory";
        return false;
    }
    description = std::string(prop.name) + " (compute " + std::to_string(prop.major) + "." +
                  std::to_string(prop.minor) + ", " + std::to_string(prop.totalGlobalMem >> 20) + " MB)";
    return true;
}
