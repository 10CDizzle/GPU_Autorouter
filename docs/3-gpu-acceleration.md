# 3. GPU acceleration

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · [2 How it works](2-how-it-works.md) · **3 GPU** ·
[4 Process](4-development-process.md) · [5 Why this approach](5-why-this-approach.md) ·
[6 Build & run](6-building-and-running.md) · [7 Code tour](7-code-tour.md) · [8 Status](8-status-and-roadmap.md)

The path search, which takes more than 99% of routing time, runs on an NVIDIA GPU through CUDA. This
page explains how, what it achieved, and what we tried that didn't help.

**Files:** `src/core/CudaSearch.cu` (kernel and host code), `src/core/CudaSearch.h` (plain C++
interface), `src/core/PathSearch.h` (the interface both back ends implement).

---

## The result

On an RTX 4090 against the same router on the CPU (Release build):

| Board | CPU | GPU | Speed-up |
|---|---|---|---|
| A64-OlinuXino (6 layers, 411 nets) | ~117 s, 384 nets | ~25-30 s, 380-391 nets | **~4x** |
| RoyalBlue54L-Feather (8 layers) | ~15 s, 47 nets | ~3-4 s, 46-50 nets | **~4.5x** |
| interf_u (2 layers, 110 nets) | 19-35 s, 103-109 nets | 6-8 s, 102-107 nets | **~3x** |
| small boards (9-49 nets) | 0.02-0.9 s | 0.08-0.7 s | about equal |

(December 2026, with target bounds; they made the CPU faster too, see below.)

On small boards about 70 ms of CUDA start-up evens things out. The GPU is the default whenever one is
present, and the CPU takes over when it isn't.

---

## The challenge: A* is sequential

The CPU search (A\*) expands one cell at a time, always the most promising one, using a priority
queue. That strict order is what makes A\* efficient, and it is also what makes it hard to
parallelise: step 1,000 depends on the outcome of step 999.

So the GPU uses a different algorithm that reaches the same answers in **parallel rounds**.

## The GPU search: a parallel wavefront

Picture the search as a wave spreading out from the source pad:

1. **Every cell on the wave's edge (the frontier) is expanded at the same time**: each looks at its
   8 neighbours and its via, and offers them a cheaper cost if it has one.
2. Cells whose cost improved form the next frontier.
3. Repeat until no cell can still beat the best route found to the target.

Because cells are relaxed in parallel, a cell may receive a cost and later a better one; the
algorithm simply re-expands it ("label correcting"). Three details keep this efficient and exact:

- **Labels are packed for atomic updates.** Each cell's best cost and the neighbour it came from are
  packed into one 64-bit number, `cost << 32 | parent`. One `atomicMin` updates both at once, so
  thousands of threads can offer improvements to the same cell without locks, and the cost and
  parent always agree.
- **A* pruning.** A cell is dropped if its cost plus the optimistic remaining distance can't beat the
  best route already found, using the same estimate as the CPU.
- **Near-far bands.** Expanding everything at once would waste work on cells far from the likely
  route. The frontier is split into a **near** band (cost estimate below a threshold) and a **far**
  list that waits. When the near band runs dry, the threshold moves up to the cheapest waiting cell.
  This keeps the parallel search close to A\*'s best-first order. The band is 32 grid pitches wide.

The result is a cheapest path under **exactly the same cost model** as the CPU search: length,
congestion, history, bends and vias.

## Mapping it onto the hardware

**One search per thread block, many searches at once.** Each search runs in one block of 1024
threads on one of the GPU's streaming multiprocessors (SMs); the RTX 4090 has 128. Up to one search
per SM runs concurrently, each with its own scratch memory, allocated the first time a slot is
needed.

**Each round has two phases:**

1. *Decide*, one thread per frontier cell: drop it (it can't win), park it in the far list, or
   mark it for expansion. This phase is deliberately cheap, because far cells are looked at again
   every time the band moves.
2. *Expand*, eight threads per cell: each thread handles one of the 8 step directions (and one via
   target). The 8 neighbours of a cell lie in three short runs of memory, so a warp's reads for 4
   cells touch about a dozen cache lines instead of 32.

   Together, these two changes took A64 from 55 s to about 27 s.

**Compact data.** For each rule set the grid is packed so a neighbour costs two memory reads: an
8-byte `(owner, pad net)` pair for the fixed obstacles and a 4-byte `usage | history` word for the
congestion (history in 1/1024 fixed point).

**Keeping the GPU's copy up to date cheaply.** The router changes the congestion maps after every
net it routes. Instead of re-uploading tens of megabytes each time, the router tells the search
which cells changed (`PathSearch::CongestionChanged`), and only those values are sent and scattered
on the GPU. History changes once per pass and is recopied whole.

**Some work stays on the CPU.** The strict pass's quick "is this pad walled in?" probe runs on the
CPU, where it is cheap; only the searches that need a real answer go to the GPU.

## Batching: where the speed actually comes from

A single search on a single SM is only somewhat faster than A\* on a fast CPU core. GPU memory is
built for wide, regular access, and a search jumps around the grid. The large win comes from running
**many searches at once** on different SMs.

The router therefore groups nets into **batches** (see [How it works](2-how-it-works.md#routing-several-nets-at-once)):

- **Negotiation passes:** a batch holds nets whose pad areas are at least 1 mm apart, so they hardly
  interact.
- **Strict pass:** a batch holds only nets whose search windows plus keep-out halos cannot touch.
  This is a hard guarantee that batching can't create a clearance violation.

Within a batch, each step searches for the next pad of every net in the batch, all in one GPU launch.

### Are bigger batches worth it? Measured: no

Batches on dense boards are small (about 2 nets, 1.2 searches per GPU launch on A64), so bigger
batches looked like the next lever. Two ways of getting them were built, tested and measured:

- **Validated batches.** Nets may overlap. Afterwards each net's paths are checked against exactly
  what it would have seen if the nets had been routed one after the other: the new keep-outs of the
  nets before it and the old ones of the nets after it. A search's cost only reads the cells on its
  path, so if none of those keep-outs touch them, the path is still the cheapest (and, in the
  strict pass, legal). A net that fails the check gets its old route back and is routed again.
- **Clusters for big nets.** A net is connected pad by pad, one step per pad, so a ground net with
  300 pads takes 300 steps, alone. Instead its pads are split into about &radic;n clusters
  (k-means) that grow their own trees at the same time, then merge in rounds (each with its
  nearest, union-find). 300 steps become about 40.

Both work: zero clearance violations and every net connected in every run. On A64, clusters cut
the search steps by 60% and validated batches raised the nets per batch from 2.0 to 3.4. Neither
made routing faster:

| A64, GPU, 4 runs each | Search steps | Critical path | Time | Nets routed |
|---|---|---|---|---|
| Default | 13,134 | 848 M | 23.6 s | 386.0 |
| Clusters (nets of 8+ pads) | 5,567 | 833 M | 21.9 s | 385.0 |

The *critical path* is the expansions of the largest search in each step, summed; it tracks GPU
time without the ±20% wall-clock noise of this machine. It hardly moved because the steps that
disappeared were short, local searches. Adding validated batches on top (a separate series) left
the critical path within a few percent as well. The time is in long searches: nets with fewer than 8 pads
take about 70% of it, and in the late negotiation passes a step averages ~25 ms with a single
search that floods much of the board. No batching can shorten that. On interf_u validated
batches were slower, and clusters cost StickHub a net in most runs. Both are off by default and
available as experiments (`RoutingSettings::validate_batches`, `cluster_min_groups`).

## Cheaper searches: target bounds

Since the time is in long searches, the next step was to look at what they do. The router can log
every search above a size (`AUTOROUTER_LOG_SEARCHES`) and break each pass down by search size
(`AUTOROUTER_PASS_STATS`). On A64 the late passes each ran 10-30 searches of 1-5 million
expansions, on a grid of 4.2 million cells: they flooded the board. Most of them then took
almost the straight route, e.g. a pad 8 cells away reached by a 19-cell path after 3.8 million
expansions. By pass 10 crossing one contested cell costs as much as ~100 mm of track, so A\* has
to rule out every detour on the board before it accepts the crossing.

Three ways to bound those floods were measured (CPU: five bend costs per variant, since a single
run of a chaotic router proves little; GPU: 3-5 runs):

| Idea | Result |
|---|---|
| **Search windows** in negotiation (a box around the two pads, grown when a path reaches its edge, as in VPR) | ~40% faster, but A64 routed ~8 nets fewer and interf_u ~5: some floods find detours negotiation needs. Off; `AUTOROUTER_WINDOW_MM`. |
| **Capping the congestion price** (it grows to ~1,900) | at 100: A64 12% less work with the same completion, no gain elsewhere; at 30: nets lost. Off; `AUTOROUTER_PRESENT_CAP`. |
| **Target bounds** (an exact, sharper estimate near walled-in pads: see [How it works](2-how-it-works.md#a-sharper-estimate-near-the-target)) | same cheapest paths, much less work where pads are walled in. **On by default.** |

Measured with target bounds (search work = expansions on the CPU, critical path on the GPU):

| Board | CPU, 5 bend costs: nets | CPU: search work | GPU: critical path | GPU: time |
|---|---|---|---|---|
| RoyalBlue | 48.6 -> 48.8 | **-45%** | **-54%** | 5.7 s -> 3.2 s |
| A64 | 387.0 -> 387.0 | **-23%** | -16% | ~7% faster |
| interf_u | 106.6 -> 105.6 | -1% | about equal | about equal |
| StickHub | 44.8 -> 44.8 | -7% | - | - |

The bound is computed on the CPU, so on the GPU only pads whose last search expanded 5,000+ cells
get one; on A64 that is still ~2.4 s of a ~27 s run. On the GPU, A64 averaged about 384 nets with
bounds against 387 without (20 and 11 runs), inside its 380-391 spread; the CPU shows no difference.
What is left on A64 are floods caused by congestion *along* the route, which a bound around the
target cannot see; the next lever there is the congestion schedule itself.

## Results vary a little from run to run

Two GPU threads can offer the same cell exactly the same cost at the same moment; which one wins
depends on timing. That changes *which* of several equally cheap routes is chosen, not how good it
is.

Negotiated routing is **chaotic**: a tiny difference early on grows into a different final layout.
That is why GPU results are given as ranges. The CPU router is exactly as sensitive. Changing its
bend cost by ±10-20% moves interf_u between 103 and 109 routed nets. The two back ends show the
same spread of completion; the CPU is simply repeatable, which is why it is the reference in tests.

## What we tried that didn't help

These were implemented, measured and rejected. Both are documented in the code so they aren't
retried blindly.

| Idea | What happened |
|---|---|
| **Let overlapping nets share a batch** (far bigger batches) | 3x faster on interf_u, but completion fell from ~106 to 96/110. Nets that can't see each other keep fleeing into the same free space, so negotiation stops converging. Kept as an experiment knob only. |
| **Search for several pads of one net per step** (more parallelism for big nets) | No faster and slightly worse completion on all three large boards. A launch lasts as long as its longest search, and the extra searches go to farther pads, so they are the long ones. Off by default. |
| **Validated batches and clusters** (bigger batches, fewer steps) | Correct, but no faster; see above. Off by default. |
| **Negotiation windows, a congestion-price cap** | Faster, but fewer nets (windows), or a gain on one board only (cap); see target bounds above. |
| **Weighted A\*** (estimate x 1.2-1.5) | Little gain and more copper: the floods are not long straight searches. `AUTOROUTER_HEURISTIC_WEIGHT`. |
| **A narrower band** (12-16 pitches instead of 32) | Faster over the first 2-3 passes, but slower over full runs, whose later passes spread costs wider. |
| **Issuing every memory read up front** (latency hiding) | Barely helped. Measuring cycles per round showed the kernel was limited by memory *throughput*, not latency, which led to the 8-threads-per-cell layout instead. |

## Limits and next steps

- A round costs about 20,000-30,000 GPU cycles for about 250-450 expansions. The kernel is limited
  by one SM's scattered memory throughput.
- **The time is in long searches, not in the number of steps** (see above). Target bounds took out
  the floods around walled-in pads; what is left (congestion along a route) needs a gentler
  congestion-cost schedule, or one search spread over several SMs.
- Target bounds are computed on the CPU, one after another (~2.4 s on A64). Computing them on the
  GPU, or in parallel threads, would remove that.
- `RouteBoard` prints the **critical path**: the expansions of the largest search in each step,
  summed. It approximates GPU time without the machine-load noise of wall-clock timings.
- The router's own bookkeeping (claiming and releasing halos) is still sequential on the CPU; it's
  small today, but will matter once the search gets much faster.

## Diagnostics

| Environment variable | Effect |
|---|---|
| `AUTOROUTER_CUDA_STATS=1` | Print rounds per search, expansions per round, launches, batch sizes and cycles at the end of a run |
| `AUTOROUTER_CUDA_SLOTS=N` | Cap the number of concurrent searches |
| `AUTOROUTER_CUDA_DELTA=P` | Band width in grid pitches (default 32) |
| `AUTOROUTER_BATCH_SEPARATION=mm` | Spacing between nets in a negotiation batch (negative: ignore overlap) - experiment |
| `AUTOROUTER_SPECULATIVE_REACH=f` | Search several pads per net per step - experiment, 0 = off |
| `AUTOROUTER_CLUSTERS=N` | Grow nets of N+ pads in clusters - experiment (0 = off, the default) |
| `AUTOROUTER_CLUSTER_MERGE=0` | With clusters: join them to the root's one by one instead of merging in rounds |
| `AUTOROUTER_BATCH_VALIDATE=1` | Validated batches - experiment (`AUTOROUTER_BATCH_TILE=mm`: footprint tile size, default 2) |
| `AUTOROUTER_PASS_STATS=1` | Per pass: searches and expansions by search size (decades), and the critical path |
| `AUTOROUTER_LOG_SEARCHES=N` | One line per search of N+ expansions: net, size, how far the path strays, its cost and bound |
| `AUTOROUTER_TARGET_BOUND_MM=m` | Target bound box margin (default 2, 0 = off; also `RouteBoard --target-bound`) |
| `AUTOROUTER_BOUND_MIN_EXP=N` | Bound only pads whose last search expanded N+ cells (default 5000) |
| `AUTOROUTER_WINDOW_MM=m` | Negotiation windows - experiment (`AUTOROUTER_WINDOW_GROW_CONFLICT=1`: also grow while in conflict) |
| `AUTOROUTER_PRESENT_CAP=f` | Cap the present-congestion factor - experiment |
| `AUTOROUTER_HEURISTIC_WEIGHT=w` | Weighted A\* on both back ends - experiment |

The test suite (`tests/CudaSearchTests.cpp`) runs the GPU search side by side with the CPU A\* on
real board grids with random congestion. It checks that both agree on whether a path exists, that
every GPU path is legal step by step, and that the costs are comparable. A separate test checks that
incremental congestion updates reach the GPU.

---

[← 2. How the router works](2-how-it-works.md) · Next: [4. Our development process →](4-development-process.md)
