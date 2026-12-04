# 4. Our development process

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · [2 How it works](2-how-it-works.md) · [3 GPU](3-gpu-acceleration.md) ·
**4 Process** · [5 Why this approach](5-why-this-approach.md) ·
[6 Build & run](6-building-and-running.md) · [7 Code tour](7-code-tour.md) · [8 Status](8-status-and-roadmap.md)

An autorouter is easy to make *look* like it works and hard to make *actually* work: a picture full
of tracks says nothing about whether two of them are 0.01 mm too close. This page describes the
working method that keeps the project honest, and why each habit is there.

---

## The principles

### 1. Correct first, then fast

The project was built in a deliberate order, each layer standing on a tested one below it:

```mermaid
flowchart LR
    A["1. Board model<br/>and parser"] --> B["2. Parser<br/>regression tests"]
    B --> C["3. CPU router<br/>(reference)"]
    C --> D["4. Profile and<br/>optimise the CPU"]
    D --> E["5. GPU back end,<br/>tested against the CPU"]
    E --> F["6. GUI and<br/>worker thread"]
```

The GPU work only started once the CPU router produced clean, connected results on every sample
board. The CPU router was not thrown away afterwards: it is the **reference implementation**. The GPU
search is tested against it, and the CPU takes over automatically where no GPU is available.

### 2. Check independently - never trust the thing you're testing

The router knows where it *thinks* the copper is, from its grid. The checker (`BoardCheck`) is
deliberately written without the grid: it measures real distances between real copper shapes and
follows real connectivity. A bug in the grid, the margins or the geometry output therefore shows up
as a failed check instead of hiding behind consistent-but-wrong internal data.

This caught real problems. Grid discretisation once left tracks a few micrometres too close; the
fix was extra margins (0.2 pitch for fixed obstacles, 0.5 pitch for routed copper). A net once
looked disconnected; the checker revealed the designer's pads physically overlapped, so the
checker learned to test polygon overlap.

### 3. Test on real boards, across the history of the file format

Synthetic tests are necessary but not enough. `tests/pcb_files/` holds ten boards, chosen to cover
different kinds of difficulty:

| Category | Board | Why it's there |
|---|---|---|
| simple | ecc83-pp | smoke test (KiCad 9 format) |
| through-hole heavy | pic_programmer | big obstacles; KiCad 10 format (nets named on items) |
| medium density | interf_u | 110 nets, a real negotiation workload |
| fine pitch | StickHub | 0.5 mm-pitch USB-C, hemmed-in pads |
| dense SMD | Thermal_Camera | small parts packed tightly |
| mixed, 6 layers | A64-OlinuXino | 411 nets, a BGA, net classes; the stress test |
| 8 layers | RoyalBlue54L-Feather | many layers, many net classes from `.kicad_pro` |
| impossible | unroutable (hand-made) | a pad walled in by other copper: must fail cleanly |
| no nets / empty | no_nets, empty_board (hand-made) | edge cases that must not crash |

Any `.kicad_pcb` dropped into that folder is picked up automatically. Every board gets a geometric
consistency check: track ends must land on pads of the same net, which catches placement and net-code
bugs. The boards of each KiCad format generation also have exact parse expectations (counts,
positions, net classes). The full route of every board (the `[slow]` tests) is checked for clearance
and connectivity.

### 4. Ratchet, don't regress

The full-board test holds a **baseline per board**: the number of nets routed when it was last
updated. A change that routes fewer nets fails the test. When the router improves, the baseline is
raised and stays there. The CPU baselines are exact (the CPU is deterministic); the GPU baselines
are floors set below its normal run-to-run spread.

### 5. Measure before optimising

The router reports where its time goes (`RoutingResult::stats`, printed by `RouteBoard`): time per
phase, number of searches, failed searches, expansions per second. The GPU adds its own counters
(`AUTOROUTER_CUDA_STATS=1`). Every optimisation started from a measurement, and several measurements
overturned the obvious guess:

- **The CPU router's slowness wasn't where expected.** Failed searches were only 2% of searches but
  46% of the time. All of them came from the strict pass, each flooding 1.4 million cells before
  giving up. Confining strict searches to a window and adding a cheap enclosure probe took the
  strict pass on A64 from 78 s to 1.4 s, and the saved time bought more negotiation passes.
- **The GPU kernel wasn't latency-bound.** The first theory was that each round waited on a chain
  of dependent memory reads. Restructuring the reads barely helped. Measuring cycles per round
  showed it was throughput-bound instead, which pointed to the 8-threads-per-cell layout that
  actually worked.
- **Short benchmarks can mislead.** A narrower GPU band looked best over 2-3 passes but was slower
  over full runs.

### 6. Respect chaos: compare distributions, not single runs

Negotiated routing amplifies tiny differences. Before calling a change better or worse, we perturb
the run (e.g. the bend cost by ±10%) and compare the spread. That is how we found that the CPU's
110/110 on interf_u was a lucky outcome (104-110 is its real range). It is also how we found that
the GPU's slightly lower single-run number was within that range, not a quality regression.

### 7. Write down what didn't work

Negative results are recorded where the next person will look: in the code, next to the switch
that turns the idea back on, with the numbers. Examples are preferred layer directions (more vias,
lower completion), overlapping GPU batches (negotiation stops converging) and several pads per net
per step (no faster). Rejected ideas stay available as experiment switches; they don't clutter the
default path.

### 8. Make it visible

Numbers alone hide layout problems. `RouteBoard` writes **before/after pictures** of every route, with
unrouted connections drawn as dashed lines, and `tools/render_boards.ps1` does it for every sample
board in one go. The desktop app shows the same thing live and can highlight any net.

---

## Practical conventions

- **Library boundaries are enforced by the build.** The routing core never includes wxWidgets or
  CUDA headers. The test executable links only the core libraries, so any GUI dependency creeping in
  breaks the build.
- **Small, described commits.** Each commit message says what changed, why, and what was measured.
- **The project notes stay current.** `CLAUDE.md` holds concise engineering notes: build commands,
  architecture, conventions, current status and the experiment switches. They are updated in the
  same commit as the change they describe; AI coding assistants also read them.
- **Decisions with trade-offs are made explicitly.** For example: plain C++ types in the core
  instead of wx types, the order of the work, and making the GPU the default only once it was ahead
  on every board.

## A typical change, end to end

1. **Reproduce and measure.** Run `RouteBoard` on the affected boards; note completion, time and the
   statistics lines.
2. **Write or extend a test.** Use a synthetic board with a known answer if possible, otherwise a
   regression check on a sample board.
3. **Make the change.**
4. **Run the fast suite** (`AutorouterTests.exe`), then the full-board suite (`"[slow]"`, in
   Release, a few minutes).
5. **Compare over a few runs or settings** if the change affects routing results.
6. **Look at the pictures** (`tools/render_boards.ps1`).
7. **Update the notes and baselines; commit** with the measurements in the message.

---

[← 3. GPU acceleration](3-gpu-acceleration.md) · Next: [5. Why this approach →](5-why-this-approach.md)
