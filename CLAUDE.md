# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

GPU_Autorouter is a PCB autorouting application built with C++17 and wxWidgets 3.3.0. It parses KiCad PCB files (.kicad_pcb) and is building automated trace routing (A* / negotiated congestion). The project is designed to support GPU acceleration via CUDA (currently optional - builds with or without CUDA toolkit).

User-facing documentation: `readme.md` (landing page) and `docs/1-...8-*.md` (primer, how it works,
GPU, development process, why this approach, build & run, code tour, status & roadmap; images in
`docs/images`). Keep their numbers and option lists in step with the code when behaviour changes.

## Build System

This project uses CMake (minimum version 3.18) with a modular structure:

### Build Commands

```bash
# Configure (from repository root)
cmake -B build -S .

# Build all targets
cmake --build build

# Run tests
cd build
ctest --output-on-failure
```

### Running Individual Tests

```bash
# Run the test executable directly with Catch2 filters (MSVC path shown)
./build/windows-msvc-debug/tests/Debug/AutorouterTests.exe "[parser]"      # inline-board parser tests
./build/windows-msvc-debug/tests/Debug/AutorouterTests.exe "[boards]"      # regression tests on tests/pcb_files
./build/windows-msvc-debug/tests/Debug/AutorouterTests.exe "[routing]"     # Route() contract tests
./build/windows-msvc-debug/tests/Release/AutorouterTests.exe "[slow]"       # full routes of every board (hidden; use Release)
```

On Windows, CMake ships with the VS Build Tools (not on PATH):
`C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`.
The existing build tree is `build/windows-msvc-debug` (preset `windows-msvc-debug`).

### Routing Boards from the Command Line / Pictures

`tools/RouteBoard` (no wx) prints board stats, routes all nets with the board's rules, runs the
clearance/connectivity checks and writes `<name>_before.svg` / `<name>_after.svg` (failed nets drawn
as a dashed ratsnest). `tools/render_boards.ps1` runs it on every test board and converts the SVGs to
PNG with headless Chrome/Edge into `build/route_images/` (plus `summary.txt`).

```bash
./build/windows-msvc-debug/bin/Release/RouteBoard.exe tests/pcb_files/simple_2layer/ecc83-pp.kicad_pcb --out-dir out
pwsh ./tools/render_boards.ps1            # all boards -> build/route_images
```

### Running the GUI Application

```bash
./build/windows-msvc-debug/bin/Debug/PCBAutorouterApp.exe            # GUI
./build/windows-msvc-debug/bin/Debug/PCBAutorouterApp.exe board.kicad_pcb   # GUI, opening a board
./build/windows-msvc-debug/bin/Debug/PCBAutorouterApp.exe -t --pcb <file.kicad_pcb>   # headless, prints JSON
```

## Architecture

### Library Structure

1. **KiCadParser** (`src/kicad/`) - reads .kicad_pcb text into an S-expression tree
   - Classes: `KicadPcb` (file loading, UTF-8 paths), `SexpParser`, `SexpNode` (with `head()`, `find()`, `atomAt()` helpers)
   - Plain C++17, no wxWidgets

2. **AutorouterCore** (`src/core/`) - board model, KiCad-to-model conversion, routing
   - `Geometry.h`: `Vec2`, `BBox`, `RotateKicad`, arc tessellation, point/segment helpers
   - `PcbData`: the canonical board model (`PcbPad`, `PcbTrack`, `PcbVia`, `PcbZone`, `PcbOutlineEdge`, nets, copper layers)
   - `PcbParser`: converts the S-expression tree to `PcbData` (KiCad 4/5 and 6+ syntax)
   - `AutorouterCore`: load + `Route(settings, netCodes)`; router in `RoutingGrid`, `PathSearch`, `GridRouter`
   - `BoardCheck`: clearance/connectivity checks independent of the router
   - **Plain C++17, no wxWidgets**, so the same data can feed CUDA code. Depends privately on KiCadParser.

3. **PCBAutorouterApp** (`src/gui/`) - wxWidgets GUI, the only target that links wxWidgets
   - Classes: `MyApp`, `MyFrame`, `PcbCanvas`, `LayerControlPanel`, `AutorouterDialog`
   - Converts core types at its edge (`wxString::FromUTF8`, `Vec2` -> screen points)
   - `PcbCanvas`: own double-precision view transform (screen = mm * scale + offset), anti-aliased
     `wxGraphicsContext` (Direct2D on Windows), culls to the window, batches paths per layer/colour.
     Wheel zooms about the cursor, any-button drag pans, a click highlights a net, failed nets are
     drawn as a dashed ratsnest (`SpanningTreeEdges`).
   - Routing runs on a `std::thread` against a copy of the board; progress and the result come back
     through `CallAfter`; Tools > Cancel Routing sets `cancel_requested` (the board stays unchanged).
     Closing the window cancels and joins first.

### Board Model Conventions

- **Coordinates**: absolute board millimetres, KiCad frame (X right, Y **down**). Footprint-relative
  pad/graphic coordinates are converted to absolute in `PcbParser`; nothing downstream sees footprints.
- **Rotation**: degrees, KiCad convention (positive = counter-clockwise on screen); use `RotateKicad`.
  Pad `rotation` is the absolute orientation as stored in the file.
- **Copper layers**: indices 0..N-1 top to bottom (0 = F.Cu, then In1.Cu.., N-1 = B.Cu).
  Multi-layer items use `LayerMask` (bit i = layer i). `*.Cu` and `F&B.Cu` are expanded by the parser.
- **Nets**: identified by KiCad **net code** (`netCode`); 0 = no net. `GetNets()` is in declaration
  order and is *not* indexed by code - use `FindNet(code)` / `FindNetCode(name)`.
  `GetRoutableNetCodes()` returns nets with >= 2 pads.
- Pads with no copper and no hole (paste/mask-only apertures) are dropped. Pads without a net are kept
  (they are obstacles). Arc tracks and Edge.Cuts arcs/circles are tessellated into straight segments.

### Include Path Convention

All source files use includes relative to `src/`: `#include "core/PcbData.h"`, `#include "kicad/Sexp.h"`,
`#include "gui/PcbCanvas.h"` (via `target_include_directories(... PUBLIC <src>)`).

### Routing Implementation

`AutorouterCore::Route(settings, netCodes)` removes the existing tracks/vias of those nets
(`remove_existing_routing`, default true) and runs `GridRouter`, which adds `autorouted` tracks and vias
to `PcbData`.

- Net classes: `PcbData` holds `NetClass`es (index 0 = Default) and a net -> class map, from KiCad 4/5
  `net_class`/`add_net` or the `.kicad_pro` (`PcbParser::ApplyProjectFile`: KiCad 6 per-class `nets`,
  `netclass_assignments`, wildcard `netclass_patterns`; explicit beats pattern). `RulesForNet()` gives
  a net's `NetRules` (settings' rules for Default nets, the class's otherwise if `use_net_classes`).
  Pair clearance = max of the two nets' clearances.
- `RoutingGrid`: flat 3D arrays (x, y, copper layer) over the outline bbox, one obstacle map per
  *rule set* (distinct `NetRules` among routed nets). Fixed obstacles (pads, remaining copper,
  outline + edge clearance, keepouts) are grown by pair clearance + track_width/2 (+0.2 pitch margin)
  into `TrackOwner(rs)` (0 free, net code, -1 blocked); 2D `ViaOwner(rs)` is grown by pair clearance +
  via_diameter/2. `PadNet(rs)` lets a net enter its own pads (even inside neighbouring pads'
  keep-outs: fine pitch), except where fixed tracks/vias of other nets keep tracks out
  (`ClosePadCell`: a track on the pad's edge would reach past it); such cells are not pad terminals.
- `PathSearch` / `AStarSearch`: A* over cells with 8-way moves and through-via layer changes.
  `PathSearch` is the back-end interface (`CreatePathSearch` picks one from `settings.search_backend`);
  `FindPaths` runs a batch of independent searches, and the router reports congestion edits through
  `CongestionChanged` / `HistoryChanged` so a device copy stays in sync. Costs come from `SearchCosts`
  (usage, via usage, history, rule set). `bend_cost` (default 0.2 mm per 45 deg, judged from the parent's direction) straightens
  routes; `preferred_directions` (default off: it added vias and lowered completion on the samples)
  penalises moves against a layer's axis.
- Target bounds (`RoutingSettings::target_bound_mm`, default 2; `RouteBoard --target-bound`): late
  negotiated searches flooded the board (crossing congestion at present factor ~1000 outweighs any
  detour). Before a negotiated search of a pad whose last search expanded >= 5000 cells
  (`kBoundMinExpansions`), `TargetBound` (PathSearch.cpp) runs a backward Dijkstra in a box around
  the targets (bends ignored -> lower bound), stopping at the first box-edge cell: K. Heuristic =
  max(octile, dist to box + K) outside, max(octile, min(box cost, K)) inside (`SearchCosts::bound*`,
  box map uploaded per query on the GPU): admissible and consistent, so paths keep their cost
  (`SearchBoundTests`, bends off). K = `kUnreachableCost` prunes everything outside. Measured:
  RoyalBlue search work -45% (CPU) / -54% (GPU), A64 -23% / -16%, completion equal over 5 bend costs;
  bounds cost ~2.4 s of an A64 GPU run. Measured and off (env knobs only): negotiation windows
  (`AUTOROUTER_WINDOW_MM`, -40% time but -8 nets on A64), a present-factor cap
  (`AUTOROUTER_PRESENT_CAP`), weighted A* (`AUTOROUTER_HEURISTIC_WEIGHT`). Diagnostics:
  `AUTOROUTER_PASS_STATS=1` (searches by size per pass), `AUTOROUTER_LOG_SEARCHES=N`.
- Keeping pre-routed copper (`remove_existing_routing = false`, `RouteBoard --keep-routing`, dialog
  checkbox): `BuildTerminalGroups` merges pads joined by a net's existing copper
  (`BoardCheck::ConnectedCopper`, same touching test as `IsNetConnected`) into one group and adds
  the piece's track/via cells as terminals (`NetJob::keptCopper/keptPads`, also used by the pour
  regrouping). Pieces without pads are plain copper. Kept copper is a fixed obstacle for other nets,
  so it is never ripped up; the writer keeps it (`GetReroutedNets()` is empty).
- `GridRouter`: PathFinder-style negotiated congestion. Nets (shortest first) grow as trees, pad by
  pad. Each routed net claims keep-out "halos" into every rule set's `m_usage[k]` (3D, track
  centrelines) and `m_viaUsage[k]` (2D, via centres), sized for the pair, with a 0.5 pitch margin
  for diagonal steps; a search only reads its own rule set's maps. Conflicting nets are ripped up and
  rerouted for `routing_passes` (default 15) with growing present/history costs, then a final strict
  pass treats halos as hard obstacles so the output is clearance-clean. Strict searches are confined
  to a window around the target pad and its nearest connected pad (>= 5 mm margin) and are preceded by
  a bounded "enclosure probe" (`RegionEnclosed`) from each side; pads proven unreachable in a
  negotiated pass are not searched again. `RoutingResult::stats` breaks down time, searches and
  expansions; `RouteBoard` prints it. Profile: >99% of time is A* search (~3.8 M expansions/s).
- Batches: nets are routed in batches of up to `PathSearch::BatchSize()` (1 on the CPU, so the order
  is the classic sequential one). Each step searches one more pad of every net in the batch at once
  (`NetSearch` / `NextTargets` / `FinishSearches`). Searching several pads of one net per step is
  implemented but off (`AUTOROUTER_SPECULATIVE_REACH`): measured, it was no faster - a batch lasts
  as long as its longest search - and completed slightly fewer nets.
  Negotiated batches only hold nets whose terminal boxes are >= 1 mm apart (letting overlapping nets
  route blind to each other stopped negotiation converging); strict batches only hold nets whose
  windows plus the largest keep-out cannot touch, so the output stays clearance-clean.
  Two experiments, both correct, neither faster, both off (roadmap item 3):
  - Clusters (`RoutingSettings::cluster_min_groups`, `AUTOROUTER_CLUSTERS=N`): big nets (no pours) on
    a back end with spare slots grow in ~sqrt(n) k-means clusters at once (`NetSearch::Phase::Clusters`),
    merge in Boruvka rounds with union-find (`Merge`), then join leftovers to the root's tree (`Join`).
    A64: 60% fewer steps but only ~2% less critical path; StickHub 44 instead of 45.
  - Validated batches (`RoutingSettings::validate_batches`, `AUTOROUTER_BATCH_VALIDATE=1`): nets picked
    by tile footprints (`UpdateFootprint`), routed with all members ripped up (`RipUpBatch` saves the
    old routes); `SettleBatch` checks each net's path cells against what a one-by-one route would
    have seen (earlier members' new halos + the rest's old ones; costs only read usage on path cells)
    and restores the old route of any net that fails, to route it again (first net fails -> `solo`).
  `RoutingStats::critical_expansions` (largest search per step, summed) is the noise-free proxy for
  GPU time; wall-clock varies +-20% between identical runs. RouteBoard prints it and nets per batch.
- Copper pours (`use_copper_pours`, default **off**, `RouteBoard --pours`): zones store their current fill as
  `filled_polygon` islands (`PcbZone::fills`; teardrop zones are flagged and ignored). Pours are
  *refilled*, never obstacles: other nets route through them. A pour net's pads are grouped by the
  islands they touch (`PadTouchesFill`); a group's terminals are its pads plus a sparse lattice of
  island cells (`RoutingGrid::FillCells`), and pour nets search from the group's pads to the tree.
  Live islands = fill cells not under other nets' halos (+ erosion for zone clearance / min width);
  pour nets are regrouped by live islands every time they are ripped up, and a pour net split by
  others is rerouted in the next pass. After routing, `BuildPourCorridors` traces the pour cells
  that join pads (BFS over live cells, 4-connected) and claims them like tracks, so cutting a
  corridor is a negotiated conflict and a wall in the strict pass; corridors are never emitted.
  `RepairPours` reroutes still-split pour nets strictly while that helps. Under BGAs other nets'
  vias leave no live cells (conservative), so GND balls there need tracks.
  Checked independently by `PourRefill` (BoardCheck): each stored island rasterised at 0.05 mm minus
  autorouted copper of other nets (clearance + min width / 2), 4-connected pieces;
  `IsNetConnected(..., &pours)` counts connections through them.
  Experiment knobs: `AUTOROUTER_POUR_COST` (history preload on pours: worse), `AUTOROUTER_POUR_DEBUG`.
  Measured (CPU): on saves 9-36% copper and connects power nets through planes, but completes
  fewer nets on dense boards (interf_u 106 vs 110, RoyalBlue 46 vs 48, A64 384 vs 391, StickHub
  44 vs 45), mostly GND balls under BGAs; hence off by default. `[slow][pours]` holds its baselines.
- Hemmed-in pads (fine pitch, e.g. USB-C at 0.5 mm) get off-grid escape stubs checked exactly with
  `CopperIndex`; pads smaller than a cell get a micro-stub to their nearest cell.
- `AutorouterCore::DefaultSettingsFor(board)` uses the board's Default net class
  (`net_class` in KiCad 4/5 files, `.kicad_pro` for KiCad 6+) and a pitch of ~(track+clearance)/2.5.
- `BoardCheck`: independent clearance check and connectivity check (`IsNetConnected`) used to
  validate router output; keep it independent of the grid. `ConnectedCopper` exposes its notion of
  connected pieces (used to keep pre-routes).
- `PcbWriter` (`WriteRoutedKicadPcb` / `SaveRoutedKicadPcb`): edits a copy of the source text, using
  `SexpNode::begin/end` byte offsets. It cuts the segments/arcs/vias (and teardrop zones) of
  `PcbData::GetReroutedNets()` and appends the autorouted tracks/vias before the final `)` in the
  file's dialect: net codes, or net names for KiCad 10 (no net table); quoted layers if the file
  quotes them; `uuid` (>= 20231007), `tstamp` (>= 2020) or no id. Numbers use `std::to_chars` (locale
  safe). It copies the `.kicad_pro` next to a new destination. `RouteBoard --save-board`; GUI File >
  Save Routed Board As.... Tested by re-reading (`WriterTests.cpp`); not yet validated with KiCad.

Status (Release, see the `[slow]` test baselines): CPU (deterministic reference): 100% on
Thermal_Camera, ecc83, pic_programmer, StickHub; interf_u 109/110 in ~19 s; RoyalBlue 47/69 in ~15 s;
A64 384/411 in ~117 s. GPU (the default, RTX 4090): interf_u 102-107 in 6-8 s, A64 380-391 in
~25-30 s, RoyalBlue 46-50 in ~3-4 s; small boards are on par (~70 ms CUDA start-up). Completion is
chaotic: bend costs 0.16-0.24 move interf_u between 103 and 109 and A64 between 384 and 390 on the
CPU, so judge changes over several runs or settings (e.g. 5 bend costs on the CPU), never one; the
default-setting baselines can be lucky. Search effort itself varies +-10% per GPU run, and timings
are noisy under machine load: compare time per critical-path expansion. All clearance-clean and
connected (one unexplained, unreproduced violation in ~100 A64 GPU runs, December 2026: see docs/8).
Tune with `RouteBoard --bend-cost/--via-cost/--directions/--no-net-classes/--cpu/--target-bound`.
Blind vias are not supported yet.

## Testing

Catch2 v2 (header-only, bundled at `lib/wxWidgets-3.3.0/3rdparty/catch`). Tests link only the core
libraries - no wxWidgets - which also guards that the core stays wx-free. `tests/TestMain.cpp` supplies main().

- `SexpParserTests.cpp`, `GeometryTests.cpp`: unit tests
- `PcbParserTests.cpp`: small inline boards in KiCad 4/5 and 6+ syntax with hand-computed expectations
- `BoardRegressionTests.cpp`: exact counts/positions for the sample boards, plus a consistency check
  that free track ends land on same-net pads (catches placement and net-code bugs)
- `RoutingTests.cpp`: synthetic boards with known answers (on the default back end) + full
  Thermal_Camera route (CPU), checked for clearance and connectivity. `"[slow]"` (hidden) routes every
  sample board on the CPU (exact baselines) and on the GPU (floors below its run-to-run spread) - run
  it in Release.
- `BoardCheckTests.cpp`: the checker itself
- `CudaSearchTests.cpp`: GPU search vs CPU A* on real grids with random congestion (same reachability,
  legal paths, comparable cost), and incremental congestion updates
- `SearchBoundTests.cpp`: target bounds keep path costs (CPU and GPU, bends off) and cut the work
  around walled-in pads
- `KeepRoutingTests.cpp`: keeping pre-routed copper (partly routed boards, kept copper intact, clean,
  connected; saved files keep their tracks)
- `TestBoards.h`: board discovery and `LoadBoardCached()` - Catch2 re-runs a test case per leaf
  SECTION, so always load boards through the cache.

Place `.kicad_pcb` files in `tests/pcb_files/` (any subdirectory) and they are picked up automatically. Sample boards
cover the categories in `tests/pcb_files/description.txt` (sources and licences in `credits.txt`;
the KiCad demo boards are GPLv3+). Formats span KiCad 4 (2017) to KiCad 10 (nets named on items, no
net table). The `[slow]` test holds a per-board baseline of routed nets: raise it when the router
improves.

## wxWidgets Integration

wxWidgets 3.3.0 is built from source (`lib/wxWidgets-3.3.0/`, not tracked in git) as a static library.
Link targets: `wx::core`, `wx::base`. Only `src/gui/` may include wx headers.

## CUDA Support

CMake enables the CUDA language if the toolkit is found (CUDA 12.9 and an RTX 4090 on the dev machine;
`CMAKE_CUDA_ARCHITECTURES` defaults to `native`, the existing build tree uses 89). `src/core/CudaSearch.cu`
is then compiled into AutorouterCore with `AUTOROUTER_HAS_CUDA`; without CUDA, `SearchBackend::Cuda`/`Auto`
fall back to the CPU. `RoutingSettings::search_backend` defaults to `Auto` (the GPU when there is one);
tests that compare exact results pin `SearchBackend::Cpu`. Core headers must stay free of wx and CUDA headers (`CudaSearch.h` is plain C++).

`CudaSearch` (one 1024-thread block per search, up to one per SM; slots get their scratch on first use):
- Near-far label-correcting wavefront with A* pruning, same cost model as `AStarSearch`. Labels are
  64-bit `cost << 32 | parent` updated with `atomicMin`; cells beyond the current f band wait in a
  far list (band width `AUTOROUTER_CUDA_DELTA`, default 32 pitches: 12-16 looks better over 2-3
  passes but is slower over full runs, whose later passes spread costs wider). Enclosure probes for
  strict searches run on the CPU (`AStarSearch::ProvenUnreachable`).
- Each round has two phases: a thread per frontier cell decides prune / far / expand (cheap, since
  far cells are re-scanned often), then a group of 8 threads expands each cell, one step direction
  (and one via target) per thread, so a warp's neighbour loads touch ~12 cache lines instead of 32.
- Device maps per rule set are packed: `int2 (owner, padNet)` and `uint32 usage | history << 16`
  (history in 1/1024 fixed point); usage edits are scattered incrementally, history changes recopy.
- A round is bound by one SM's scattered-memory throughput (~20k cycles for ~250 expansions on 2
  layers, ~30k on 6-8 layers), so the speed-up comes from batches. On A64, nets with < 8 pads now
  take ~70% of search time, and late passes average ~25 ms per step with one flooding search: the
  next lever is search cost, not batch size.
- Diagnostics: `AUTOROUTER_CUDA_STATS=1` prints rounds, launches and cycles; `AUTOROUTER_CUDA_SLOTS`
  caps concurrent searches; `AUTOROUTER_BATCH_SEPARATION` (mm, negative = ignore overlap) is an
  experiment knob for negotiated batches.
- `tests/CudaSearchTests.cpp` (`[cuda]`, skipped without a device) checks it against the CPU A*.

## Code Organization Principles

1. **Library boundaries**: no GUI or wx code in AutorouterCore or KiCadParser
2. **PcbData is canonical**: extend it rather than adding parallel board representations
3. **Parser does KiCad semantics**: format quirks (versions, footprint transforms, layer wildcards)
   are resolved in `PcbParser`, so the router and GUI see clean absolute data
4. **Include conventions**: always `#include "module/Header.h"` from `src/`
5. **Units**: millimetres, `Vec2`; parse numbers with the locale-independent helpers in `PcbParser.cpp`
