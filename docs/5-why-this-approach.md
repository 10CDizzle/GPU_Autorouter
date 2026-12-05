# 5. Why this approach

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · [2 How it works](2-how-it-works.md) · [3 GPU](3-gpu-acceleration.md) ·
[4 Process](4-development-process.md) · **5 Why this approach** ·
[6 Build & run](6-building-and-running.md) · [7 Code tour](7-code-tour.md) · [8 Status](8-status-and-roadmap.md)

Every design choice buys something and costs something. This page lists the upsides of the choices
made here, and is honest about the trade-offs that come with them.

---

## The upsides

### Reads KiCad boards directly

Most open-source autorouting with KiCad goes through the Specctra DSN/SES exchange: export the board,
route it in a separate program, import the session back. This project reads `.kicad_pcb` files
itself, including the `.kicad_pro` project's net classes and their wildcard patterns, from KiCad 4
through KiCad 10.

**Why it matters:** no export step to get wrong, no information lost in translation, and the design
rules the designer set in KiCad are the ones used.

### Clean output, guaranteed twice

The final strict pass treats every other net's keep-out as a wall, so the router cannot emit a
clearance violation. Then an **independent checker**, which doesn't use the router's grid at all,
measures the real copper and confirms it. Every net reported as routed is also verified to be
connected.

**Why it matters:** an autorouter that occasionally produces a short circuit is worse than none,
because someone has to find the problem. Here, a net is either routed correctly or reported as
unrouted (and drawn as a ratsnest), never silently wrong.

### Negotiation instead of first-come, first-served

Sequential routers are at the mercy of net order: early nets take the best space. Negotiated
congestion (the PathFinder algorithm, proven in FPGA routing) lets every net route, measures who is
fighting over what, raises the price of contested space and tries again. Nets with alternatives move
aside; nets without keep their spot.

**Why it matters:** better completion on dense boards, and results that don't hinge on an arbitrary
ordering choice.

### Design rules per net class

Each net is routed with its own class's track width, clearance and via size, and the clearance
between two nets is the larger of their two clearances. The grid holds one obstacle map per distinct
rule set, so a wide power track and a thin signal track each get exactly the room they need.

### A GPU back end that cannot drift from the reference

The CPU and GPU searches implement one interface (`PathSearch`) and one cost model. The test suite
runs them side by side on real boards and checks they agree, so the fast path can't quietly diverge
from the trusted one. Without a GPU, or after a CUDA error mid-run, the router falls back to the
CPU and finishes the job.

**Why it matters:** 3-4.5x faster routing on large boards with no change in what "correct" means,
and the software still runs on any Windows PC.

### A clean, reusable core

The routing core (`src/core`) is plain C++17: no GUI types, no CUDA headers in its interfaces.
The same library serves:

- the desktop app (`src/gui`),
- the command-line tool (`tools/RouteBoard`), which runs without any GUI and suits scripts and CI,
- the test suite, which links no GUI code at all,
- the CUDA kernels, which can include the core headers directly.

**Why it matters:** the routing logic can be tested, scripted and profiled without clicking through
a window, and a future back end (a different GPU API, a cluster) only has to implement one interface.

### A responsive app

Routing runs on a worker thread against a copy of the board, with live progress and a working
Cancel. The view is drawn with double-precision coordinates and anti-aliasing, so 0.1 mm tracks look
right at any zoom. Clicking copper highlights its whole net, and unrouted connections are shown as
a ratsnest.

### Built to be understood

Every stage reports statistics, `RouteBoard` writes before/after pictures, the experiments that
failed are documented with their numbers, and the code follows written conventions (millimetres
everywhere, KiCad's coordinate frame, one canonical board model). See
[Our development process](4-development-process.md).

---

## The trade-offs

| Choice | What it costs | How we live with it |
|---|---|---|
| **A fixed grid** (cells about (track + clearance)/2.5 apart) | Memory grows with board area x layers (A64: 4.2 M cells per rule set); routes follow 45-degree grid directions | Pitch is chosen from the rules, so tracks can still pass as tightly as allowed; off-grid escape stubs handle fine-pitch pads |
| **Grown obstacles plus safety margins** | Slightly conservative: a route that would fit with micrometres to spare may be refused | Margins are a fraction of a grid step, and the independent checker proves they are enough |
| **Negotiation passes** | Routing several times costs time | The GPU makes passes cheap; the default is 15 |
| **GPU results vary between runs** | Not bit-for-bit repeatable | The CPU path is deterministic and is the test reference; GPU completion lies within the CPU's own sensitivity range |
| **Windows-first build** | Linux/macOS aren't tested yet | Core and tools are plain C++17 and CMake; only the build scripts and GUI testing are Windows-specific today |
| **Pours are opt-in** | By default, nets meant to connect through a plane are routed as tracks (KiCad's refill still makes a valid board) | With `--pours` the planes do the connecting and the copper drops 10-35%, at a cost of a few nets on dense boards ([details](2-how-it-works.md#copper-pours-optional)) |

---

[← 4. Our development process](4-development-process.md) · Next: [6. Building and running →](6-building-and-running.md)
