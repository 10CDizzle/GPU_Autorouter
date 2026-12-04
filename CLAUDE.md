# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

GPU_Autorouter is a PCB autorouting application built with C++17 and wxWidgets 3.3.0. It parses KiCad PCB files (.kicad_pcb) and is building automated trace routing (A* / negotiated congestion). The project is designed to support GPU acceleration via CUDA (currently optional - builds with or without CUDA toolkit).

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
   - Converts core types at its edge (`wxString::FromUTF8`, `Vec2` -> device points)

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
(`remove_existing_routing`) and runs `GridRouter`, which adds `autorouted` tracks and vias to `PcbData`.

- Net classes: `PcbData` holds `NetClass`es (index 0 = Default) and a net -> class map, from KiCad 4/5
  `net_class`/`add_net` or the `.kicad_pro` (`PcbParser::ApplyProjectFile`: KiCad 6 per-class `nets`,
  `netclass_assignments`, wildcard `netclass_patterns`; explicit beats pattern). `RulesForNet()` gives
  a net's `NetRules` (settings' rules for Default nets, the class's otherwise if `use_net_classes`).
  Pair clearance = max of the two nets' clearances.
- `RoutingGrid`: flat 3D arrays (x, y, copper layer) over the outline bbox, one obstacle map per
  *rule set* (distinct `NetRules` among routed nets). Fixed obstacles (pads, remaining copper,
  outline + edge clearance, keepouts) are grown by pair clearance + track_width/2 (+0.2 pitch margin)
  into `TrackOwner(rs)` (0 free, net code, -1 blocked); 2D `ViaOwner(rs)` is grown by pair clearance +
  via_diameter/2. `PadNet` lets a net enter its own pads.
- `PathSearch` / `AStarSearch`: A* over cells with 8-way moves and through-via layer changes; the
  interface is where a CUDA back end plugs in. Costs come from `SearchCosts` (usage, via usage, history,
  rule set). `bend_cost` (default 0.2 mm per 45 deg, judged from the parent's direction) straightens
  routes; `preferred_directions` (default off: it added vias and lowered completion on the samples)
  penalises moves against a layer's axis.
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
- Hemmed-in pads (fine pitch, e.g. USB-C at 0.5 mm) get off-grid escape stubs checked exactly with
  `CopperIndex`; pads smaller than a cell get a micro-stub to their nearest cell.
- `AutorouterCore::DefaultSettingsFor(board)` uses the board's Default net class
  (`net_class` in KiCad 4/5 files, `.kicad_pro` for KiCad 6+) and a pitch of ~(track+clearance)/2.5.
- `BoardCheck`: independent clearance check and connectivity check (`IsNetConnected`) used to
  validate router output; keep it independent of the grid.

Status (Release, see the `[slow]` test baselines): 100% on Thermal_Camera, ecc83, pic_programmer,
StickHub, interf_u; RoyalBlue 48/69; A64 391/411 in ~135 s. Timings are noisy under machine load. All clearance-clean and connected. Tune with `RouteBoard --bend-cost/--via-cost/
--directions/--no-net-classes`.
Copper zones are ignored (not obstacles, not connections); blind vias and keeping pre-routes are not
supported yet.

## Testing

Catch2 v2 (header-only, bundled at `lib/wxWidgets-3.3.0/3rdparty/catch`). Tests link only the core
libraries - no wxWidgets - which also guards that the core stays wx-free. `tests/TestMain.cpp` supplies main().

- `SexpParserTests.cpp`, `GeometryTests.cpp`: unit tests
- `PcbParserTests.cpp`: small inline boards in KiCad 4/5 and 6+ syntax with hand-computed expectations
- `BoardRegressionTests.cpp`: exact counts/positions for the sample boards, plus a consistency check
  that free track ends land on same-net pads (catches placement and net-code bugs)
- `RoutingTests.cpp`: synthetic boards with known answers + full Thermal_Camera route, checked for
  clearance and connectivity. `"[slow]"` (hidden) routes every sample board - run it in Release.
- `BoardCheckTests.cpp`: the checker itself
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

CMake enables the CUDA language if the toolkit is found (CUDA 12.9 is installed on the dev machine).
No kernels yet. Core headers must stay free of wx and other host-only dependencies so they can be
included from `.cu` files.

## Code Organization Principles

1. **Library boundaries**: no GUI or wx code in AutorouterCore or KiCadParser
2. **PcbData is canonical**: extend it rather than adding parallel board representations
3. **Parser does KiCad semantics**: format quirks (versions, footprint transforms, layer wildcards)
   are resolved in `PcbParser`, so the router and GUI see clean absolute data
4. **Include conventions**: always `#include "module/Header.h"` from `src/`
5. **Units**: millimetres, `Vec2`; parse numbers with the locale-independent helpers in `PcbParser.cpp`
