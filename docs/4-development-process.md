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
lower completion), overlapping GPU batches (negotiation stops converging), several pads per net
per step (no faster), validated batches of overlapping nets (bigger batches, no faster), and
copper pours as fixed obstacles or with a crossing cost (both lower completion; see the case study
below). Rejected ideas stay available as experiment switches; they don't clutter the
default path.

Bigger GPU batches are a second example. The roadmap said batches were small and that bigger safe
batches were the next lever. An exact validation scheme made them bigger, and nothing got faster.
Counting search steps showed that half of A64's came from a few nets with hundreds of pads, routed
one pad per step, so those nets were grown in clusters: 60% fewer steps. A first comparison said
that was 15% faster; four runs of each, plus a noise-free measure (the critical path of
expansions), said 2%, because the steps removed were short ones. Clusters also cost StickHub a
net. The time is in a few long searches in the congested late passes, which no batching can
shorten, so the next lever is search cost (roadmap item 7). Both mechanisms stay in the code as
tested experiments, off by default. The lesson repeated: one run of a chaotic, noisy system can
show a gain that isn't there.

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
  same commit as the change they describe.
- **Decisions with trade-offs are made explicitly.** For example: plain C++ types in the core
  instead of wx types, the order of the work, and making the GPU the default only once it was ahead
  on every board.

## Case study: copper pours

The copper-pour feature shows the whole process on one problem, including a hypothesis that turned
out to be only partly right.

**The hypothesis.** The docs' roadmap said: on the large boards, some unrouted nets are ones the
designers connected through copper pours (planes), so using pours should raise completion.

**First attempt: treat the stored fill as fixed copper.** Pours connect their net and block every
other net. Measured on five boards, completion collapsed: A64 went from 391 to 240 nets, RoyalBlue
from 48 to 9, Thermal_Camera from 49 to 24. The stored fill leaves gaps exactly where the original
tracks ran; once the pour's own clearance is added, those corridors are too narrow to reroute
through. Rejected within an hour, with the numbers recorded.

**Second attempt: refill, as KiCad does.** Pours are not obstacles. Other nets route through them
and the pour gives way, and the router recomputes after routing which pads each pour still joins.
That only means something if it is checked, so the independent checker got its own refill (a
0.05 mm raster, separate from the router's grid). It immediately caught two router bugs: diagonal
"pinch points" counted as copper, and long tracks that crossed an island without ending near it
were ignored by the check itself.

**A surprise in the data.** RoyalBlue suddenly had 51 "pour nets". Looking at the file showed why:
263 of its 269 zones are *teardrops*, small fillets KiCad 7+ stores as zones. They belong to the old
routing, so they are now recognised and ignored.

**Making the pour negotiate.** Ground kept failing, because other nets cut the plane it relied on
late in routing, at no cost to them. Two ideas were measured:

- An extra cost for crossing any pour made things worse.
- Claiming the *corridors* through the pour that actually join ground's pads, like tracks, made
  cutting them a negotiated conflict. That fixed ground on interf_u in every run.

**The verdict, on the deterministic CPU router** (GPU runs were too noisy to decide this):

| Board | Nets routed (pours on / off) | Copper saved |
|---|---|---|
| interf_u | 106 / 110 | 9% |
| RoyalBlue | 46 / 48 | 23% |
| A64 | 384 / 391 | 5% |
| StickHub | 44 / 45 | 25% |
| Thermal_Camera, pic_programmer, ecc83 | 100% / 100% | 15-36% |

The hypothesis was half right. The six power nets A64 could not finish **do** connect through their
planes with pours on. But A64's remaining failures are mostly memory and processor signals around
its BGA, not power nets. With pours, the ground pins under the BGA, where other nets' vias perforate
the planes, often can't count on the plane and need tracks of their own. Overall completion is lower
on dense boards.

**The decision.** Pours are implemented, tested, and **off by default**. Routing without them still
gives a valid board, because KiCad refills the pours around the tracks; turning them on trades a few
nets for much less copper. A dedicated full-board test holds the pour baselines so the feature
can't quietly regress, and the next step is recorded on the roadmap: a finer model of the plane
copper between BGA vias.

What this shows about the process:

- **Measure the idea, not just the code.** The feature works and is verified; whether it should be
  the default is a separate, empirical question.
- **Use the deterministic reference to decide.** The GPU's run-to-run spread was larger than the
  effect being measured.
- **Look at the data when a number surprises you.** That is how the teardrops were found.
- **An independent check pays for itself.** It found real bugs on the first day.

## Case study: making the searches cheaper

The bigger-batches work had shown that the time is in a few long searches. This round started by
asking what those searches actually do, rather than how to run more of them.

**Look before fixing.** Two new diagnostics (search sizes per pass, and a log line per big search)
showed that late-pass searches flooded the whole board and then mostly took the straight route.
The flood was A\* proving that no detour beat crossing a contested cell, once crossing one cost as
much as 100 mm of track.

**Judge variants over several settings.** Negotiated routing is chaotic, so each candidate was run
over five bend costs on the deterministic CPU, plus several GPU runs. That decided things a single
run could not: search windows were ~40% faster but cost nets on two boards, a cap on the congestion
price helped one board only, and only the exact option kept completion everywhere: a sharper
estimate near walled-in pads (target bounds).

**Exactness is tested, not assumed.** A new test runs every search with and without the bound and
requires the same path cost, on both back ends (with bend costs off, where the search is provably
optimal). Measuring caught the first version doing *more* work: its estimate was correct but not
consistent, so the CPU search revisited cells. The fix made the estimate consistent and the
revisiting unnecessary. The test itself had a bug at first: its wall of congestion was one cell
thick, and diagonal steps slipped through it.

**Baselines can be lucky.** The CPU test baselines are taken at the default bend cost, and that
setting happened to suit the old code: interf_u routed 110 nets there but 104-110 across bend
costs. With target bounds the default-setting numbers dropped (interf_u 110 -> 109, A64 391 -> 384)
while the five-setting averages held (A64 387.0 -> 387.0). The baselines were lowered, with the
reason in a comment, rather than tuning the feature to the lucky setting.

**A slowdown that wasn't.** A64 seemed to have become 20% slower on the GPU. Timing the old and
new binaries alternately showed the same time per unit of search work; the difference was in how
much searching that particular run needed, which varies by ±10% from run to run.

**A test scenario can be wrong, and still find a real bug.** The first test for keeping pre-routed
copper kept every other track segment of every net. On StickHub that scattered dangling copper
everywhere, and a third of the nets failed. The picture showed it was the scenario, not the router,
so the test now keeps whole nets there. But the same test made the independent checker report a
clearance violation, and that one was real and older than the feature: a net could use any cell of
its own pads, even next to another net's fixed via, and a track centred on the pad's edge reached
past it. Keeping copper made fixed vias next to pads common enough to show it.

**And one thing is still open.** In one of roughly a hundred GPU runs of A64 that day, the checker
reported one clearance violation. Forty-five further runs, with and without the new feature, were
clean, and GPU runs can't be replayed. It may have been the pad-edge bug above, which can occur
wherever fixed copper of other nets sits next to pads, but that is unproven, so it is recorded on
the [roadmap page](8-status-and-roadmap.md) rather than claimed fixed.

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
