# 2. How the router works

[Home](../readme.md) · [1 Primer](1-autorouting-primer.md) · **2 How it works** · [3 GPU](3-gpu-acceleration.md) ·
[4 Process](4-development-process.md) · [5 Why this approach](5-why-this-approach.md) ·
[6 Build & run](6-building-and-running.md) · [7 Code tour](7-code-tour.md) · [8 Status](8-status-and-roadmap.md)

This page follows a board through the router from file to finished copper. Each step names the
source file that implements it, so you can read the code alongside.

```mermaid
flowchart LR
    A[".kicad_pcb<br/>+ .kicad_pro"] --> B["Read<br/>PcbParser"]
    B --> C["Board model<br/>PcbData"]
    C --> D["Grid<br/>RoutingGrid"]
    D --> E["Negotiated passes<br/>GridRouter + PathSearch"]
    E --> F["Strict pass"]
    F --> G["Tracks & vias<br/>back into PcbData"]
    G --> H["Independent check<br/>BoardCheck"]
    H --> I["App view /<br/>SVG pictures"]
```

---

## Step 1 - Read the board

**Files:** `src/kicad/` (S-expression reader), `src/core/PcbParser.cpp`

KiCad stores boards as nested parenthesised lists ("S-expressions"), e.g.
`(segment (start 10 20) (end 15 20) (width 0.25) (layer "F.Cu") (net 3))`. The reader turns the
text into a tree, and the parser turns the tree into the **board model** (`PcbData`).

The parser absorbs all of KiCad's format quirks, so nothing downstream ever sees them:

- **Every coordinate becomes absolute board millimetres.** KiCad stores pad positions relative to
  their footprint, rotated with the footprint; the parser applies those transforms.
- **Layer wildcards are expanded.** `*.Cu` becomes "every copper layer"; `F&B.Cu` becomes top
  and bottom.
- **Five format generations are handled**, from KiCad 4 (2017) to KiCad 10, where net names are
  written on each item instead of in a net table.
- **Design rules come along.** Net classes (track width, clearance, via size per group of nets) are
  read from the board file in older formats, or from the `.kicad_pro` project file next to it in
  newer ones. That includes wildcard patterns such as "every net named `/USB/*`".
- **Arcs are turned into short straight segments**, and pads with no copper (paste-only openings)
  are dropped.

## Step 2 - Lay a grid over the board

**File:** `src/core/RoutingGrid.cpp`

The router works on a 3D grid of cells: x and y across the board, one slice per copper layer.
The spacing (**pitch**) is chosen from the board's rules: about (track width + clearance) / 2.5,
typically 0.1 mm, so tracks can pass between pads as closely as the rules allow.

A cell answers one question: **may the centre line of a track of this net pass through here?**
To answer it, every fixed obstacle is "grown" by the clearance plus half the track width before it
is drawn into the grid:

```
   real pad          grown pad (keep-out for track centre lines)
   +------+          ..............
   |      |          .  +------+  .
   |      |    ->    .  |      |  .    margin = clearance + track_width / 2
   +------+          .  +------+  .
                     ..............
```

Growing the obstacles once means a path search only has to look at single cells, never at
distances. Obstacles are pads, existing copper that isn't being rerouted, the board edge (plus edge
clearance) and keep-out zones. Each cell records an **owner**: free, blocked, or belonging to one
net, which may then pass through its own pads.

Because different net classes have different widths and clearances, the grid keeps **one obstacle map
per distinct rule set**; a 0.5 mm power track needs a wider berth than a 0.15 mm signal track.
There is also a 2D map of where a **via** may be centred, grown by via radius + clearance.

### Getting out of tight spots

Fine-pitch parts (e.g. a USB-C connector with 0.5 mm pin spacing) have pads so close together that
the grown obstacles cover the pads' own cells. For these **hemmed-in pads** the router computes short
off-grid **escape stubs**, checked exactly against real copper geometry, that lead out to a free
grid cell. Pads smaller than one cell get a micro-stub to their nearest cell.

## Step 3 - Find a path (the search)

**File:** `src/core/PathSearch.cpp` (CPU), `src/core/CudaSearch.cu` (GPU)

A search connects a set of **source** cells (everything already connected in a net) to a set of
**target** cells (the next pad). From each cell a route may step to its 8 neighbours on the same
layer (straight or 45 degrees) or drop a **via** to another layer.

Every step has a **cost**, and the search finds the cheapest route:

```
cost of a step = length  x (1 + history)  x (1 + present_factor x usage)
               + bend cost for each 45-degree turn
               + via cost when changing layer
```

- **length**: 1 or 1.41 cells (diagonal), so shorter routes win;
- **usage**: how many *other* nets currently claim this cell (see step 4);
- **history**: how often this cell has been fought over in earlier passes;
- **bend cost**: a small penalty per turn, which straightens routes into tidy lines;
- **via cost**: vias take space on every layer and add manufacturing cost, so they aren't free.

On the CPU this is the classic **A\*** algorithm: always expand the cell that looks cheapest
counting both the cost so far and an optimistic estimate of the remaining distance. The GPU version
reaches the same answers by a different, parallel method; see the [GPU page](3-gpu-acceleration.md).

A net with many pads is built as a **tree**: start from one pad, connect the nearest unconnected pad
to everything connected so far, and repeat.

## Step 4 - Negotiate (rip up and reroute)

**File:** `src/core/GridRouter.cpp`

If nets were routed once, in order, the first ones would grab the best space and the last ones would
fail. Instead the router uses **negotiated congestion**, the "PathFinder" idea from chip design:

```mermaid
flowchart TD
    A["Pass 1: route every net,<br/>shortest first.<br/>Overlaps are allowed but cost extra."] --> B{"Any nets<br/>overlapping?"}
    B -- no --> E["Done"]
    B -- yes --> C["Make contested cells more expensive:<br/>present cost grows each pass,<br/>history cost accumulates"]
    C --> D["Rip up and reroute only<br/>the conflicting nets"]
    D --> B
```

Every routed net claims a **keep-out halo** around its tracks and vias, sized for the clearance
between it and each other rule set. In the negotiation passes another net *may* enter a halo, but
it pays for it, and the price rises every pass. Cells that keep being fought over gain permanent
**history** cost. Nets that can find another way gradually move out, and the net that most needs a
spot keeps it. By default there are 15 passes.

## Step 5 - The strict pass: make it legal

Any nets still in conflict after the last negotiation pass are ripped up once more and rerouted with
**halos as hard walls**. Nets that cannot be completed this way are reported as failed and drawn as a
ratsnest, but **what is emitted never violates the clearance**.

Two tricks keep this pass fast, found by profiling (see [Process](4-development-process.md)):

- Each strict search is confined to a **window** around the two pads it joins (at least 5 mm of
  margin), instead of flooding the whole board when no legal path exists.
- A cheap bounded **enclosure probe** first checks whether either end is walled in completely; if so,
  the full search is skipped.

## Step 6 - Emit copper

Each path, a list of grid cells, becomes real geometry: straight runs merge into single track
segments, and layer changes become vias with the net's via size. Escape stubs are added as short
tracks. Everything new is flagged `autorouted`.

## Step 7 - Check independently

**File:** `src/core/BoardCheck.cpp`

The checker never looks at the grid. It measures real distances between real copper shapes: track
to track, track to pad, via to everything. It reports any pair of different nets closer than their
required clearance, and verifies with a union-find that every net reported as routed really joins all
of its pads. The command-line tool exits with an error code if either check fails, and the test
suite runs it on every sample board.

---

## Copper pours (optional)

**Files:** `src/core/GridRouter.cpp` (`BuildTerminalGroups`, `RegroupByLivePours`,
`BuildPourCorridors`, `RepairPours`), `src/core/BoardCheck.cpp` (`PourRefill`)

A **pour** (or zone) is a filled copper area of one net, typically ground. With pours turned on
(`RouteBoard --pours`, or the checkbox in the app's Autorouter dialog), the router treats them the
way KiCad does: a pour is **refilled** around new copper. Other nets may route straight through
it, and the pour gives way, keeping its clearance from them. Working with that means four things:

1. **Pads on the same island start out connected.** Each island of a pour's stored fill joins the
   pads it touches (directly, or through thermal-relief spokes). The router only connects the
   resulting groups, and a route may end anywhere on a pour: a via dropped into a ground plane next
   to a pad connects that pad.
2. **What survives is recomputed as routing goes.** An island minus everything other nets have added
   (with clearance) can split. Whenever a pour net is rerouted, its pads are regrouped by the pieces
   that survive. A pour net that other nets have split is rerouted in the next pass, like a net in
   conflict.
3. **The pour's own connections are protected.** After a pour net routes, the router traces the
   **corridors** through the pour that actually join its pads, and claims them like tracks. Another
   net that wants to cut one has to negotiate for it, and in the strict pass it cannot. The corridors
   are never drawn as tracks: the pour itself is the copper.
4. **The checker refills independently.** `PourRefill` rasterises each island at 0.05 mm, cuts out
   the new copper of other nets (clearance plus half the zone's minimum width), and checks
   connectivity through the pieces that remain, without using the router's grid.

Teardrops (the small fillets KiCad 7+ stores as zones) belong to the old routing and are ignored.

Pours are **off by default**. Measured on the sample boards, they save 9-36% of the copper and
connect power nets through their planes, but they complete a few nets fewer on the dense boards.
The losses are mostly ground pins under BGAs, where other nets' vias leave no plane copper the
router can count on (its estimate there is deliberately conservative).

## Routing several nets at once

When the search runs on the GPU, the router hands it **batches**: several nets whose areas don't
overlap are routed simultaneously, each net in its own GPU search slot. In the strict pass, batches
only hold nets whose search windows plus keep-outs cannot touch, so batching can never cause a
clearance violation. On the CPU the batch size is 1, which is exactly the classic sequential
algorithm.

Batches on dense boards are small, about two nets. Making them bigger was tried two ways and
measured: it didn't make routing faster, because the time is in a few long searches. See
[GPU acceleration](3-gpu-acceleration.md#are-bigger-batches-worth-it-measured-no).

## Where the time goes

Profiling (the router reports its own statistics) shows more than 99% of the time is in path
search; building the grid and the bookkeeping take a fraction of a second even on the largest board.
That is why the GPU work targets the search.

---

[← 1. Autorouting in plain language](1-autorouting-primer.md) · Next: [3. GPU acceleration →](3-gpu-acceleration.md)
