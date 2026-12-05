# 6. Building and running

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · [2 How it works](2-how-it-works.md) · [3 GPU](3-gpu-acceleration.md) ·
[4 Process](4-development-process.md) · [5 Why this approach](5-why-this-approach.md) ·
**6 Build & run** · [7 Code tour](7-code-tour.md) · [8 Status](8-status-and-roadmap.md)

---

## Requirements

| What | Version | Notes |
|---|---|---|
| Windows | 10 or 11 | the supported platform today |
| Visual Studio 2022 or VS 2022 Build Tools | with "Desktop development with C++" | provides the MSVC compiler and a bundled CMake |
| CMake | 3.18 or newer (3.24+ recommended) | VS ships one at `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`; it is not on `PATH` by default |
| wxWidgets source | 3.3.0 | unpack to `lib/wxWidgets-3.3.0/` (not tracked in git); built from source as a static library. Catch2, used by the tests, comes from its `3rdparty` folder |
| CUDA Toolkit | 12.x, **optional** | with its Visual Studio integration. Without it everything still builds and routes on the CPU |
| NVIDIA GPU | optional | any GPU CUDA 12 supports; developed on an RTX 4090 |

## Build

From the repository root:

```bash
# Configure. CUDA is detected automatically; by default code is compiled for the GPU in this machine.
cmake -B build/windows-msvc-debug -S .
#   or use the preset:   cmake --preset windows-msvc-debug
#   to target a specific GPU generation, e.g. RTX 40xx:   -DCMAKE_CUDA_ARCHITECTURES=89

# Build everything (use Release for real routing; Debug is much slower)
cmake --build build/windows-msvc-debug --config Release

# Or just some targets
cmake --build build/windows-msvc-debug --config Release --target RouteBoard AutorouterTests
```

The first build compiles wxWidgets, which takes a while; later builds are incremental.

| Output | Path (Release) |
|---|---|
| Desktop app | `build/windows-msvc-debug/bin/Release/PCBAutorouterApp.exe` |
| Command-line router | `build/windows-msvc-debug/bin/Release/RouteBoard.exe` |
| Test suite | `build/windows-msvc-debug/tests/Release/AutorouterTests.exe` |

When configuring, CMake reports `Found CUDA Toolkit 12.x. Enabling CUDA language support.` if the GPU
back end will be built.

---

## The desktop app

```bash
PCBAutorouterApp.exe                         # start empty; File > Open
PCBAutorouterApp.exe path/to/board.kicad_pcb # open a board straight away
```

![A net highlighted in the app](images/gui_highlight.jpg)

| To | Do |
|---|---|
| Open a board | File > Open (Ctrl+O), or pass it on the command line |
| Route | Tools > Autorouter (Ctrl+Alt+R) or the **Route** toolbar button: pick nets, rules, layers and options, then OK |
| Save the routed board | File > Save Routed Board As... (Ctrl+Shift+S): a `.kicad_pcb` you can open in KiCad |
| Cancel routing | **Cancel** toolbar button, Tools > Cancel Routing (Ctrl+.) - the board is left unchanged |
| Zoom | mouse wheel (about the cursor), toolbar buttons, `+` / `-`, Zoom To Area |
| Pan | drag with any mouse button, or the arrow keys |
| Fit the board | Zoom To Fit, or `Home` |
| Highlight a net | click a pad, track or via; click again or press `Esc` to clear |
| Show/hide layers | tick boxes in the Layers panel |
| Night mode | View > Night Mode (Ctrl+N) |

Routing runs in the background: the status bar shows progress pass by pass, and the view stays
usable. When it finishes, the routed board replaces the shown one and any unrouted connections appear
as dashed lines.

The **Autorouter dialog** has four tabs:

- **General** - which nets to route, and the number of negotiation passes;
- **Sizes & Clearances** - rules for nets in the Default class; whether other net classes use their own rules;
  whether to use the board's copper pours (off by default); whether to keep the nets' existing
  tracks and vias and route only what they leave open (off by default: they are replaced);
- **Layers** - which copper layers may be used;
- **Advanced** - grid pitch, via cost, bend cost, preferred layer directions (experimental),
  and **Search on the GPU** (on by default when a GPU is available).

The app can also route headlessly and print JSON:
`PCBAutorouterApp.exe -t --pcb board.kicad_pcb`.

### Saving the result for KiCad

**File > Save Routed Board As...** writes a `.kicad_pcb` (by default `<name>_routed.kicad_pcb`
next to the original). The writer edits a copy of the original file:

- the old tracks and vias of the rerouted nets go, along with their teardrops;
- the new ones are added in the file's own format (KiCad 4/5, 6/7 or 8-10);
- everything else (parts, pours, graphics, settings) is kept byte for byte.

For KiCad 6+ boards the `.kicad_pro` (net classes and design rules) is copied alongside.

After opening the file in KiCad, **refill the pours (B)**: they still hold the fill from before
routing. Nets the router could not finish have no copper at all in the saved file, because their
original routing was replaced too; route those by hand in KiCad. With **keep existing routing** on,
nothing is removed: the file keeps all its tracks and vias, and the new ones are added.

---

## The command-line router: `RouteBoard`

`RouteBoard` loads a board, routes every routable net with the board's own design rules, checks the
result, and writes `<name>_before.svg` and `<name>_after.svg` pictures.

```bash
RouteBoard.exe tests/pcb_files/medium_density/interf_u.kicad_pcb --out-dir out
```

```
Board:   interf_u
Layers:  2 (F.Cu B.Cu)
Size:    115.6 x 108.2 mm
Items:   379 pads, 731 tracks, 84 vias, 1 zones
Nets:    174 declared, 110 routable
Rules:   track 0.400, clearance 0.254, via 1.400/0.600 mm (interf_u.kicad_pro)
Routing: 110 nets, grid 0.100 mm, 15 passes, searching on the GPU (NVIDIA GeForce RTX 4090 (compute 8.9, 24563 MB))
Result:  Routed 104 of 110 nets: 4435.6 mm of track, 105 vias, 15 passes. (94.5%) in 6.46 s
Check:   0 clearance violations, 0 pad-entry exceptions, 0 routed nets not connected
Phases:  grid 149 ms, prepare 10 ms, negotiate 6142 ms, strict 161 ms, emit 0 ms
Search:  1606 searches in 1245 batches (27 failed, 27 of them strict in 96 ms; ...), 5829 ms in search ...
Batches: 532 nets routed in 214 batches (2.49 per batch), 0 nets sent back to route again
Nodes:   182008558 expansions (2879773 in failed searches), 31.2 M/s; critical path 161704235 (largest search per step)
```

The lines are: what was read (sizes, items, nets, rules and where the rules came from), the routing
result, the independent check (with a `Violation:` line for each clearance violation, should there
be one), where the time went (including the target bounds), how nets were batched, and the search
effort.
The critical path (largest search per step, summed) tracks GPU time without wall-clock noise.

| Option | Meaning |
|---|---|
| `--out-dir DIR` | where to write the SVGs (default: current folder) |
| `--passes N` | negotiation passes (default 15) |
| `--pitch MM` | grid pitch (default from the board's rules) |
| `--no-route` | only print the board summary and the "before" picture |
| `--via-cost MM` | cost of a via in mm of track (default 1.0) |
| `--bend-cost MM` | cost per 45-degree turn in mm of track (default 0.2) |
| `--directions` / `--no-directions` | preferred layer directions (default off) |
| `--wrong-way F` | cost factor against a layer's direction (default 1.5) |
| `--no-net-classes` | route every net with the Default class rules |
| `--pours` / `--no-pours` | use the board's copper pours to connect their nets (default off) |
| `--keep-routing` | keep the nets' existing tracks and vias; route only the connections they leave open |
| `--target-bound MM` | margin of the target bounds that sharpen the search estimate (default 2, `0` = off) |
| `--save-board` | also write the routed board as `<out-dir>/<name>_routed.kicad_pcb` (and copy its `.kicad_pro`) |
| `--gpu` / `--cpu` | force the search back end (default: GPU if available) |

**Exit codes:** 0 = success, 1 = the board could not be loaded, 2 = bad arguments,
3 = the check found a clearance violation or a disconnected "routed" net.

### Pictures of every sample board

```powershell
pwsh ./tools/render_boards.ps1                 # all boards -> build/route_images (PNG + SVG + summary.txt)
pwsh ./tools/render_boards.ps1 -Filter A64     # just one
```

The PNG conversion uses headless Chrome or Edge if installed; otherwise you get the SVGs.

---

## Tests

```bash
AutorouterTests.exe                 # the fast suite: parser, geometry, checker, routing, GPU-vs-CPU
AutorouterTests.exe "[parser]"      # one area: [parser] [boards] [routing] [cuda] [geometry] [check] ...
AutorouterTests.exe "[slow]"        # full routes of every sample board, CPU and GPU - use a Release build
ctest --test-dir build/windows-msvc-debug -C Release --output-on-failure
```

GPU tests skip themselves with a warning when no CUDA device is available. To add a sample board,
drop its `.kicad_pcb` (and `.kicad_pro`) anywhere under `tests/pcb_files/`; it is picked up
automatically. Then add its baseline to the `[slow]` test in `tests/RoutingTests.cpp`.

---

## Tuning and diagnostics

| Environment variable | Effect |
|---|---|
| `AUTOROUTER_CUDA_STATS=1` | print GPU statistics after a run (rounds, launches, batch sizes, cycles) |
| `AUTOROUTER_CUDA_SLOTS=N` | cap the number of concurrent GPU searches |
| `AUTOROUTER_CUDA_DELTA=P` | GPU band width in grid pitches (default 32) |
| `AUTOROUTER_BATCH_SEPARATION=mm` | experiment: spacing between nets in a batch (negative = ignore overlap) |
| `AUTOROUTER_SPECULATIVE_REACH=f` | experiment: search several pads per net per step (0 = off) |
| `AUTOROUTER_CLUSTERS=N` | experiment: grow nets of N+ pads in clusters on the GPU (0 = off) |
| `AUTOROUTER_CLUSTER_MERGE=0` | with clusters: join them one by one instead of in rounds |
| `AUTOROUTER_BATCH_VALIDATE=1` | experiment: validated batches of overlapping nets (`AUTOROUTER_BATCH_TILE=mm`, default 2) |
| `AUTOROUTER_POUR_COST=h` | experiment: extra cost for crossing a pour (it lowered completion) |
| `AUTOROUTER_POUR_DEBUG=1` | print the pads a split pour net leaves isolated |
| `AUTOROUTER_PASS_STATS=1` | per pass: searches and expansions by search size, and the critical path |
| `AUTOROUTER_LOG_SEARCHES=N` | one line per search of N+ expansions (net, size, detour, cost, bound) |
| `AUTOROUTER_TARGET_BOUND_MM=m` | target bound margin (default 2, 0 = off) |
| `AUTOROUTER_BOUND_MIN_EXP=N` | bound only pads whose last search expanded N+ cells (default 5000) |
| `AUTOROUTER_WINDOW_MM=m` | experiment: confine negotiated searches to windows (cost nets) |
| `AUTOROUTER_PRESENT_CAP=f` | experiment: cap the congestion price |
| `AUTOROUTER_HEURISTIC_WEIGHT=w` | experiment: weighted A\* |

---

[← 5. Why this approach](5-why-this-approach.md) · Next: [7. Code tour →](7-code-tour.md)
