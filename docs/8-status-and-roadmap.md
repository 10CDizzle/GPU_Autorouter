# 8. Status and roadmap

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · [2 How it works](2-how-it-works.md) · [3 GPU](3-gpu-acceleration.md) ·
[4 Process](4-development-process.md) · [5 Why this approach](5-why-this-approach.md) ·
[6 Build & run](6-building-and-running.md) · [7 Code tour](7-code-tour.md) · **8 Status**

---

## Where things stand

| Area | Status |
|---|---|
| Reading KiCad boards (KiCad 4-10), net classes from `.kicad_pro` | done, covered by regression tests |
| Grid router with negotiated congestion and a strict legalising pass | done |
| Net-class rules (width, clearance, via size) per net | done |
| Fine-pitch escapes (hemmed-in pads) | done |
| Independent clearance and connectivity checker | done, run on every routed board in the tests |
| CUDA search back end with batched routing | done; the default when a GPU is present |
| Desktop app: board view, net highlighting, routing on a worker thread with cancel | done |
| Command-line routing with statistics and pictures | done |
| Copper pours: refilled around new copper, connecting their nets; checked independently | done, opt-in (`--pours`) |
| Saving the routed board as a `.kicad_pcb` (KiCad 4-10 formats) | done; not yet opened in KiCad itself (no KiCad on the dev machine) |
| Keeping pre-routed copper: route only what existing tracks and vias leave open | done, opt-in (`--keep-routing`) |
| Target bounds: an exact, sharper search estimate near walled-in pads | done, on by default |

### Results on the sample boards

RTX 4090, Release build. GPU ranges reflect run-to-run variation (see the
[GPU page](3-gpu-acceleration.md#results-vary-a-little-from-run-to-run)).

| Board | Nets | CPU | GPU |
|---|---|---|---|
| ecc83-pp | 9 | 9, 0.02 s | 9, 0.08 s |
| StickHub | 45 | 45, 0.3 s | 45, 0.2 s |
| Thermal_Camera | 49 | 49, 0.9 s | 49, 0.6 s |
| pic_programmer | 34 | 34, 0.6 s | 34, 0.7 s |
| interf_u | 110 | 109 (103-109 across settings), 19-35 s | 102-107, 6-8 s |
| A64-OlinuXino | 411 | 384 (384-390 across settings), ~117 s | 380-391, ~25-30 s |
| RoyalBlue54L-Feather | 69 | 47 (47-50 across settings), ~15 s | 46-50, ~3-4 s |
| unroutable (hand-made) | 3 | 2 (by design) | 2 |

"Across settings" is the spread over bend costs 0.16-0.24 mm: negotiated routing is chaotic, so one
setting's count is partly luck (see [Process](4-development-process.md#case-study-making-the-searches-cheaper)).

Every result: zero clearance violations, every routed net connected.

![A64-OlinuXino autorouted on the GPU](images/A64_after.jpg)

*A64-OlinuXino, six layers and 411 nets, routed on the GPU in under 30 seconds. Original copper that
was kept (not rerouted) is grey; dashed lines are the remaining unrouted connections.*

## Known limitations

- **Pours cost a little completion on dense boards**, so they are off by default. With `--pours`,
  ground pins under a BGA, where other nets' escape vias perforate the plane, often can't count on
  the plane and need tracks of their own. Pour shapes aren't regenerated either: the stored fill is
  only ever cut back, never grown into space that freed up.
- **Saved boards need a pour refill in KiCad.** The saved `.kicad_pcb` keeps the pours' old fill.
  Nets the router could not finish lose their original routing (it was replaced), and groups that
  listed removed tracks keep their now-missing members (KiCad skips them). The writer is verified by
  re-reading its output with this project's parser and checks, not yet by KiCad's own DRC.
- **Through vias only.** Blind and buried vias (between inner layers only) aren't used.
- **Kept routing is taken as it is.** With `--keep-routing` the router routes around existing
  copper but never moves it, and it can't route a net tightly beside a kept one: a pair's second
  half next to a hand-routed first half needs the pair's spacing, closer than the grid allows.
- **45-degree grid geometry.** No any-angle or arc routing; no length matching or differential pairs.
- **Windows only, so far.** The core is portable C++17, but the build and the app are tested only on
  Windows.
- **Routing session files** (`.pcbroute`) store view settings only; `.ses` import isn't implemented.

## Roadmap

Roughly in order of value:

1. ~~**Copper pours**~~ - done, opt-in. Results with pours on vs off (CPU reference, measured when
   pours were added; with target bounds they are 105 / 109, 46 / 47, 383 / 384 and 44 / 45):

   | Board | Nets routed (on / off) | Copper saved |
   |---|---|---|
   | interf_u | 106 / 110 | 9% |
   | RoyalBlue | 46 / 48 | 23% |
   | A64 | 384 / 391 | 5% |
   | StickHub | 44 / 45 | 25% |
   | Thermal_Camera, pic_programmer, ecc83 | 100% / 100% | 15-36% |

   The six power nets A64 failed without pours connect through their planes with them. The cost is
   ground pins under BGAs. A finer model of the plane between vias there (KiCad keeps thin webs) is
   the next step for pours.
2. ~~**Write results back**~~ - done: File > Save Routed Board As..., `RouteBoard --save-board`.
   Next: run KiCad's DRC (`kicad-cli pcb drc`) on the saved sample boards, and offer to keep a
   failed net's original routing.
3. ~~**Bigger safe GPU batches**~~ - investigated: no speed-up. Validated batches (overlapping
   nets, checked exactly against a one-by-one route) and clusters for big nets both work, and
   made batches bigger or steps fewer (60% fewer on A64), but the critical path fell only 2-5%:
   the time is in a few long searches in the late, congested passes. Both are off by default
   (see the [GPU page](3-gpu-acceleration.md#are-bigger-batches-worth-it-measured-no)); the lever
   moved to item 7.
4. ~~**Keep pre-routed copper**~~ - done: `--keep-routing`, or the checkbox in the routing dialog.
   Pads joined by a net's existing copper count as connected, and new routes may join it anywhere.
   Every fully routed sample board needs no new copper with pours on too.
5. **Blind/buried vias** for boards that allow them.
6. **Linux build** and continuous integration running the fast suite and the CPU `[slow]` suite.
7. **Router quality and search cost:** better net ordering, pin swapping, length-aware costs for
   high-speed nets. Search cost: ~~target bounds~~ done (RoyalBlue's search work halved on both back
   ends, A64's down 16-23%; see the [GPU page](3-gpu-acceleration.md#cheaper-searches-target-bounds)).
   Next: a gentler congestion-cost schedule for the floods that remain on A64, and computing the
   bounds on the GPU (~2.4 s of an A64 run).

## Open questions

- *Answered by measurement:* pours are treated as **refillable**. Treating the stored fill as a
  fixed obstacle made completion collapse (A64 391 -> 240, RoyalBlue 48 -> 9), because the corridors
  the original tracks used are too narrow to reroute once the pour's clearance is added.
- Is a **multi-threaded CPU search** worth adding as a middle option for machines without a GPU?
  It would use the same batches the GPU uses.
- **One unexplained clearance violation.** In one of about a hundred GPU runs of A64 (December
  2026) the checker reported a single violation; 45 further runs were clean, and GPU runs can't be
  replayed. A pad-edge bug fixed the same day could have caused it (it allowed a violation wherever
  fixed copper of another net sits next to a pad), but the violation's details weren't recorded, so
  that is unproven. `RouteBoard` now prints each violation, and the checker runs on every result.

---

[← 7. Code tour](7-code-tour.md) · [Back to the start](../readme.md)
