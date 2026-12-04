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
| A64-OlinuXino (6 layers, 411 nets) | ~130 s, 391 nets | ~25 s, 383-392 nets | **~5x** |
| RoyalBlue54L-Feather (8 layers) | ~27 s, 48 nets | ~5 s, 47-50 nets | **~5.5x** |
| interf_u (2 layers, 110 nets) | 18-33 s, 104-110 nets | 6-10 s, 103-108 nets | **~3x** |
| small boards (9-49 nets) | 0.02-0.8 s | 0.07-0.6 s | about equal |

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

## Results vary a little from run to run

Two GPU threads can offer the same cell exactly the same cost at the same moment; which one wins
depends on timing. That changes *which* of several equally cheap routes is chosen, not how good it
is.

Negotiated routing is **chaotic**: a tiny difference early on grows into a different final layout.
That is why GPU results are given as ranges. The CPU router is exactly as sensitive. Changing its
bend cost by only ±10% moves interf_u between 104 and 110 routed nets. The two back ends show the
same spread of completion; the CPU is simply repeatable, which is why it is the reference in tests.

## What we tried that didn't help

These were implemented, measured and rejected. Both are documented in the code so they aren't
retried blindly.

| Idea | What happened |
|---|---|
| **Let overlapping nets share a batch** (far bigger batches) | 3x faster on interf_u, but completion fell from ~106 to 96/110. Nets that can't see each other keep fleeing into the same free space, so negotiation stops converging. Kept as an experiment knob only. |
| **Search for several pads of one net per step** (more parallelism for big nets) | No faster and slightly worse completion on all three large boards. A launch lasts as long as its longest search, and the extra searches go to farther pads, so they are the long ones. Off by default. |
| **A narrower band** (12-16 pitches instead of 32) | Faster over the first 2-3 passes, but slower over full runs, whose later passes spread costs wider. |
| **Issuing every memory read up front** (latency hiding) | Barely helped. Measuring cycles per round showed the kernel was limited by memory *throughput*, not latency, which led to the 8-threads-per-cell layout instead. |

## Limits and next steps

- A round costs about 20,000-30,000 GPU cycles for about 250-450 expansions. The kernel is limited
  by one SM's scattered memory throughput.
- On dense boards, batches average only 1.1-1.4 nets, because most nets' areas overlap. Larger safe
  batches would be the next big lever.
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

The test suite (`tests/CudaSearchTests.cpp`) runs the GPU search side by side with the CPU A\* on
real board grids with random congestion. It checks that both agree on whether a path exists, that
every GPU path is legal step by step, and that the costs are comparable. A separate test checks that
incremental congestion updates reach the GPU.

---

[← 2. How the router works](2-how-it-works.md) · Next: [4. Our development process →](4-development-process.md)
