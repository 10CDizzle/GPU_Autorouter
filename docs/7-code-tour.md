# 7. Code tour

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · [2 How it works](2-how-it-works.md) · [3 GPU](3-gpu-acceleration.md) ·
[4 Process](4-development-process.md) · [5 Why this approach](5-why-this-approach.md) ·
[6 Build & run](6-building-and-running.md) · **7 Code tour** · [8 Status](8-status-and-roadmap.md)

A map of the code for people who want to read or change it.

---

## The three libraries

```mermaid
flowchart TB
    GUI["PCBAutorouterApp<br/>src/gui - wxWidgets"] --> CORE
    TOOL["RouteBoard<br/>tools/"] --> CORE
    TESTS["AutorouterTests<br/>tests/"] --> CORE
    CORE["AutorouterCore<br/>src/core - plain C++17 (+ CUDA)"] --> KICAD["KiCadParser<br/>src/kicad - S-expressions"]
```

| Library | Folder | Depends on | Role |
|---|---|---|---|
| **KiCadParser** | `src/kicad` | nothing | Reads `.kicad_pcb` text into an S-expression tree |
| **AutorouterCore** | `src/core` | KiCadParser (privately), CUDA runtime (if built) | Board model, parser, router, checker, SVG export |
| **PCBAutorouterApp** | `src/gui` | AutorouterCore, wxWidgets | The desktop app; the only code that includes wx headers |

**Rule:** no GUI or wx code in `src/core` or `src/kicad`, and no CUDA headers in core *headers*.
The test executable links only the core libraries, so a violation breaks the build.

## `src/core`, file by file

| File | What it holds |
|---|---|
| `Geometry.h/.cpp` | `Vec2`, `BBox`, KiCad rotation, distances between points/segments/polygons, arc tessellation, spanning tree (ratsnest) |
| `PcbData.h/.cpp` | **The board model**: pads, tracks, vias, zones, outline, nets, net classes, copper layers |
| `PcbParser.h/.cpp` | S-expression tree -> `PcbData`, all KiCad versions; applies `.kicad_pro` net classes |
| `Json.h/.cpp` | A small JSON reader for `.kicad_pro` files |
| `RoutingTypes.h/.cpp` | `RoutingSettings`, `NetRules`, `RoutingResult`, `RoutingStats`, `SearchBackend` |
| `RoutingGrid.h/.cpp` | The 3D grid: obstacle maps per rule set, via maps, pad maps, terminal cells of pads |
| `PathSearch.h/.cpp` | The `PathSearch` interface, `SearchCosts`, the CPU `AStarSearch`, `TargetBound()` (the sharper estimate near a target), `CreatePathSearch()` |
| `CudaSearch.h/.cu` | The GPU back end (compiled only when CUDA is found) |
| `GridRouter.h/.cpp` | Negotiated congestion: jobs per net, batches, halos, rip-up, strict pass, emitting tracks |
| `BoardCheck.h/.cpp` | Independent clearance and connectivity checks; `PourRefill` (pours refilled around new copper); `ConnectedCopper` (a net's connected pieces, for keeping pre-routes); `CopperIndex` for exact gap queries |
| `SvgExport.h/.cpp` | Board -> SVG picture (used by `RouteBoard`) |
| `PcbWriter.h/.cpp` | Routed board -> `.kicad_pcb`: edits a copy of the source text, in its own dialect |
| `AutorouterCore.h/.cpp` | The facade: load a file, `DefaultSettingsFor(board)`, `Route(settings, nets)` |

## Using the core from your own code

```cpp
#include "core/AutorouterCore.h"
#include "core/BoardCheck.h"

AutorouterCore core;
if (!core.loadPcbFile("board.kicad_pcb")) { /* core.getLastError() */ }

RoutingSettings settings = AutorouterCore::DefaultSettingsFor(*core.getPcbData()); // board's own rules
settings.progress_callback = [](const std::string& msg) { /* show progress */ };
RoutingResult result = core.Route(settings, core.getPcbData()->GetRoutableNetCodes());

// result.nets_routed, result.failed_nets, result.stats ...
auto violations = CheckRoutedClearances(*core.getPcbData(),
    [&](int net) { return RulesForNet(*core.getPcbData(), settings, net).clearance; });
```

`Route` removes the existing tracks and vias of the nets it routes, then adds new ones (flagged
`autorouted`) to the board model. With `settings.remove_existing_routing = false` it keeps them and
routes only the connections they leave open.

## Conventions

| Topic | Convention |
|---|---|
| **Units** | millimetres everywhere, as `double`, in `Vec2` |
| **Coordinates** | absolute board coordinates in KiCad's frame: X right, **Y down** |
| **Rotation** | degrees, KiCad convention (positive = counter-clockwise *on screen*); use `RotateKicad` |
| **Copper layers** | indices `0..N-1` top to bottom (0 = F.Cu, then In1.Cu..., N-1 = B.Cu); multi-layer items use a `LayerMask` bit set |
| **Nets** | identified by KiCad **net code**; 0 = no net. `GetNets()` is in declaration order, *not* indexed by code - use `FindNet(code)` |
| **Board model** | `PcbData` is canonical: extend it instead of adding parallel representations |
| **KiCad quirks** | resolved in `PcbParser`; nothing downstream sees footprints, wildcards or version differences |
| **Includes** | always relative to `src/`: `#include "core/PcbData.h"` |
| **Numbers in files** | parsed with the locale-independent helpers in `PcbParser.cpp` |

## Extending it

**A new search back end** (another GPU API, a multi-threaded CPU search):
implement `PathSearch` (`FindPath`, optionally `FindPaths` for batches, `BatchSize`, and the
`CongestionChanged` / `HistoryChanged` hooks if you keep your own copy of the maps). Add it to
`CreatePathSearch()` and test it against `AStarSearch` the way `tests/CudaSearchTests.cpp` does.

**A new design rule or cost:** costs live in `SearchCosts` and both searches' expansion loops (keep
them identical, since the GPU test compares them). Rules flow from `NetRules` / `RulesForNet`.

**A new KiCad construct:** parse it in `PcbParser.cpp` into absolute data in `PcbData`, add a small
inline-board test in `tests/PcbParserTests.cpp` with a hand-computed expectation.

## Tests

| File | Covers |
|---|---|
| `SexpParserTests.cpp`, `JsonTests.cpp` | the readers |
| `GeometryTests.cpp` | geometry helpers |
| `PcbParserTests.cpp` | small inline boards in KiCad 4/5 and 6+ syntax, hand-computed expectations |
| `BoardRegressionTests.cpp` | exact counts and positions on the sample boards; free track ends must land on same-net pads |
| `RoutingTests.cpp` | synthetic boards with known answers; full routes of every sample board (`[slow]`) |
| `BoardCheckTests.cpp` | the checker itself |
| `CudaSearchTests.cpp` | GPU search vs CPU A\* (`[cuda]`) |
| `SearchBoundTests.cpp` | target bounds: the same path costs with and without them, on both back ends, and less work around walled-in pads |
| `KeepRoutingTests.cpp` | keeping pre-routed copper: partly routed boards finished, kept copper intact, clean and connected, saved files keep their tracks |
| `PourTests.cpp` | pour fills, pad-to-pour contact, the refill check, routing through pours (`[pours]`) |
| `WriterTests.cpp` | routed boards written back and re-read, per file format; untouched items kept verbatim (`[writer]`) |
| `TestBoards.h/.cpp` | finding the sample boards; `LoadBoardCached()` (Catch2 re-runs a test per section, so boards are parsed once) |

---

[← 6. Building and running](6-building-and-running.md) · Next: [8. Status and roadmap →](8-status-and-roadmap.md)
