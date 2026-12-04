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

### Results on the sample boards

RTX 4090, Release build. GPU ranges reflect run-to-run variation (see the
[GPU page](3-gpu-acceleration.md#results-vary-a-little-from-run-to-run)).

| Board | Nets | CPU | GPU |
|---|---|---|---|
| ecc83-pp | 9 | 9, 0.02 s | 9, 0.07 s |
| StickHub | 45 | 45, 0.3 s | 45, 0.3 s |
| Thermal_Camera | 49 | 49, 0.8 s | 49, 0.5 s |
| pic_programmer | 34 | 34, 0.6 s | 34, 0.6 s |
| interf_u | 110 | 110 (104-110 across settings), 18-33 s | 103-108, 6-10 s |
| A64-OlinuXino | 411 | 391, ~130 s | 383-392, ~25 s |
| RoyalBlue54L-Feather | 69 | 48, ~27 s | 47-50, ~5 s |
| unroutable (hand-made) | 3 | 2 (by design) | 2 |

Every result: zero clearance violations, every routed net connected.

![A64-OlinuXino autorouted on the GPU](images/A64_after.jpg)

*A64-OlinuXino, six layers and 411 nets, routed on the GPU in about 25 seconds. Original copper that
was kept (not rerouted) is grey; dashed lines are the remaining unrouted connections.*

## Known limitations

- **Copper pours (zones) are ignored.** They are neither obstacles nor connections. On real boards,
  power and ground nets are often connected through pours; the router currently has to route those
  as tracks, which costs completion on boards like A64 and RoyalBlue.
- **Routed copper isn't saved to KiCad yet.** Results are shown in the app and as pictures; writing
  them back into a `.kicad_pcb` (or a Specctra session) is still to do.
- **Through vias only.** Blind and buried vias (between inner layers only) aren't used.
- **Existing routing of the nets being routed is replaced.** Keeping hand-routed pieces and routing
  around them isn't supported yet (copper of *other* nets is respected).
- **45-degree grid geometry.** No any-angle or arc routing; no length matching or differential pairs.
- **Windows only, so far.** The core is portable C++17, but the build and the app are tested only on
  Windows.
- **Routing session files** (`.pcbroute`) store view settings only; `.ses` import isn't implemented.

## Roadmap

Roughly in order of value:

1. **Copper pours as connections and obstacles.** Treat a net's filled zones as already-connected
   copper (so pads touching the same pour island don't need tracks) and other nets' pours as
   obstacles or refillable areas. This is the most likely route to higher completion on real
   multilayer boards.
2. **Write results back** into the `.kicad_pcb` file (new `segment` and `via` items), so routed boards
   can be opened in KiCad.
3. **Bigger safe GPU batches.** On dense boards batches average 1.1-1.4 nets because most nets'
   areas overlap. Finer conflict detection (e.g. by actual search region) could raise that safely.
4. **Keep pre-routed copper** of the nets being routed, and route around it.
5. **Blind/buried vias** for boards that allow them.
6. **Linux build** and continuous integration running the fast suite and the CPU `[slow]` suite.
7. **Router quality:** better net ordering, pin swapping, length-aware costs for high-speed nets.

## Open questions

- Should pours be treated as **fixed** (route around their current fill) or **refillable** (route
  first, refill afterwards, as KiCad does)? Refillable gives more room, but needs a connectivity
  check after the refill.
- Is a **multi-threaded CPU search** worth adding as a middle option for machines without a GPU?
  It would use the same batches the GPU uses.

---

[← 7. Code tour](7-code-tour.md) · [Back to the start](../readme.md)
