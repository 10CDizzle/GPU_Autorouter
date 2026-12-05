# GPU_Autorouter

**A printed-circuit-board autorouter that reads KiCad boards directly and uses the GPU to find
routes.** Give it a board with parts placed and connections defined. It draws the copper tracks and
vias that join every connection without breaking the board's spacing rules, and it shows you the
result.

![interf_u, a 110-net KiCad demo board, autorouted in about 6-9 seconds](docs/images/interf_u_after.jpg)

*The KiCad demo board `interf_u` (two layers, 110 nets) routed from scratch. Red tracks are on the top
layer and blue on the bottom; white dots are vias. The few dashed lines are connections that were
still unrouted when it stopped.*

---

## At a glance

| | |
|---|---|
| **Input** | KiCad `.kicad_pcb` files from KiCad 4 (2017) to KiCad 10, plus the `.kicad_pro` project's net classes |
| **Output** | A routed `.kicad_pcb` to open in KiCad, plus the app's live view and SVG/PNG pictures |
| **Method** | Grid-based A* path search with *negotiated congestion* (PathFinder-style rip-up and reroute) |
| **Acceleration** | CUDA path search on NVIDIA GPUs, with the CPU version kept as the reference and fallback |
| **Guarantee** | Every result is checked by an independent clearance and connectivity checker |
| **Platform** | Windows, C++17, CMake, wxWidgets 3.3 (GUI), CUDA 12 (optional) |

### How well does it route?

Measured on the sample boards in [`tests/pcb_files`](tests/pcb_files) with an RTX 4090 (Release build).

"Nets routed" counts nets that are completely connected. The GPU number is a range because GPU runs
vary slightly from one run to the next ([why](docs/3-gpu-acceleration.md#results-vary-a-little-from-run-to-run)).

| Board | Layers | Nets | Nets routed (CPU / GPU) | Time on CPU | Time on GPU |
|---|---|---|---|---|---|
| ecc83-pp (tube preamp) | 2 | 9 | 9 / 9 | 0.02 s | 0.08 s |
| StickHub (USB hub, fine pitch) | 2 | 45 | 45 / 45 | 0.3 s | 0.2 s |
| Thermal_Camera (dense SMD) | 2 | 49 | 49 / 49 | 0.9 s | 0.6 s |
| pic_programmer (through-hole) | 2 | 34 | 34 / 34 | 0.6 s | 0.7 s |
| interf_u | 2 | 110 | 109 / 102-107 | 19-35 s | **6-8 s** |
| A64-OlinuXino (Linux computer, BGA) | 6 | 411 | 384 / 380-391 | ~117 s | **~25-30 s** |
| RoyalBlue54L-Feather | 8 | 69 | 47 / 46-50 | ~15 s | **~3-4 s** |

On the large boards the GPU is **3-4.5x faster** than the CPU, at the same completion level. Every
result has zero clearance violations and every net reported as routed is fully connected.
(Completion moves by a few nets with small changes of settings; the CPU figures are one setting's.)
Where a board doesn't reach 100%, the missing nets sit in very dense areas, such as the memory and
processor of the A64. The router can also use the boards' **copper pours** (planes) to connect
their nets (`--pours`), which saves 10-35% of the copper; it is opt-in because it completes a few
nets fewer on the dense boards. It can also **keep existing routing** (`--keep-routing`): tracks you
have routed by hand stay, and only the connections they leave open are routed. See
[Status and roadmap](docs/8-status-and-roadmap.md).

---

## Quick start

You need Windows, Visual Studio 2022 (or its Build Tools) with the C++ workload, the wxWidgets 3.3.0
source in `lib/wxWidgets-3.3.0/`, and optionally the CUDA Toolkit 12.x. The full instructions are in
[Building and running](docs/6-building-and-running.md).

```bash
cmake -B build/windows-msvc-debug -S .                                  # configure (finds CUDA if installed)
cmake --build build/windows-msvc-debug --config Release                 # build everything

# Open a board in the app; then Tools > Autorouter
build/windows-msvc-debug/bin/Release/PCBAutorouterApp.exe tests/pcb_files/medium_density/interf_u.kicad_pcb

# Or route from the command line: prints statistics, writes before/after SVG pictures
# and (with --save-board) the routed board as out/interf_u_routed.kicad_pcb
build/windows-msvc-debug/bin/Release/RouteBoard.exe tests/pcb_files/medium_density/interf_u.kicad_pcb --out-dir out --save-board

# Run the tests
build/windows-msvc-debug/tests/Release/AutorouterTests.exe
```

![The app after routing interf_u](docs/images/gui_routed.png)

---

## The documentation

The pages build on each other, but each one stands on its own.

| | Page | What it covers |
|---|---|---|
| 1 | [**Autorouting in plain language**](docs/1-autorouting-primer.md) | What a PCB is, what routing means, and why it is a hard problem. No background needed. |
| 2 | [**How the router works**](docs/2-how-it-works.md) | The whole pipeline, step by step: reading the board, the grid, the search, negotiation, the final legal pass, checking. |
| 3 | [**GPU acceleration**](docs/3-gpu-acceleration.md) | Why the GPU helps, how the CUDA search works, what was measured, and what didn't work. |
| 4 | [**Our development process**](docs/4-development-process.md) | How the project is built: reference implementations, independent checks, real test boards, measuring before optimising, recording negative results. |
| 5 | [**Why this approach**](docs/5-why-this-approach.md) | The upsides of the design choices, and the trade-offs that come with them. |
| 6 | [**Building and running**](docs/6-building-and-running.md) | Requirements, build commands, the app, the command-line tool, tests, tuning options. |
| 7 | [**Code tour**](docs/7-code-tour.md) | Where everything lives, the main classes, and the conventions the code follows. |
| 8 | [**Status and roadmap**](docs/8-status-and-roadmap.md) | Current results, known limitations, and what comes next. |

---

## The development process in brief

The full page is [Our development process](docs/4-development-process.md).

1. **Build a trustworthy reference first, then make it fast.** The CPU router came before the GPU.
   It stays in the code as the reference that the GPU is tested against, and as the fallback.
2. **Check results independently.** A separate checker that never uses the router's own data measures
   real copper distances and connectivity on every result.
3. **Test on real boards.** Ten sample boards span KiCad formats from 2017 to today: open-source
   hardware and KiCad's own demos, plus hand-made edge cases.
4. **Measure before optimising.** Built-in statistics show where the time goes. Every optimisation was
   chosen from a measurement, and a few guesses were overturned by one.
5. **Ratchet, don't regress.** Per-board baselines in the test suite only ever go up.
6. **Write down what didn't work.** Ideas that measured worse are recorded with their numbers so
   nobody repeats them blindly.

## Why this approach

The full page is [Why this approach](docs/5-why-this-approach.md).

- **KiCad-native:** reads `.kicad_pcb` files directly, with no Specctra DSN/SES export round trip.
- **Clearance-clean output, by construction and by check:** a final strict pass makes violations
  impossible, and an independent checker confirms it on every board.
- **Negotiated congestion:** nets bargain for space over several passes instead of first-come,
  first-served, so early nets don't block later ones.
- **A GPU back end that can't drift:** the CPU and GPU share one cost model and one interface, are
  tested against each other, and the CPU takes over automatically if no GPU is available.
- **A clean core:** the routing library is plain C++ with no GUI dependency, so the same code serves
  the app, the command-line tool, the tests and the CUDA kernels.

---

## Repository layout

```
src/kicad/   KiCad file reader (S-expressions)
src/core/    board model, parser, router (CPU + CUDA), checker, SVG export  - no GUI code
src/gui/     wxWidgets desktop app
tools/       RouteBoard command-line tool, render_boards.ps1 picture script
tests/       Catch2 test suite and the sample boards (tests/pcb_files)
docs/        this documentation
```

## Licence and credits

The project is released under the [MIT licence](LICENSE).

The sample boards in `tests/pcb_files` are third-party designs used as test data and keep their own
terms. Their sources are listed in [`tests/pcb_files/credits.txt`](tests/pcb_files/credits.txt); the
KiCad demo boards are GPLv3 or later.
