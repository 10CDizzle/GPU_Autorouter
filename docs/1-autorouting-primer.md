# 1. Autorouting in plain language

[Home](../readme.md) · **1 Primer** · [2 How it works](2-how-it-works.md) · [3 GPU](3-gpu-acceleration.md) ·
[4 Process](4-development-process.md) · [5 Why this approach](5-why-this-approach.md) ·
[6 Build & run](6-building-and-running.md) · [7 Code tour](7-code-tour.md) · [8 Status](8-status-and-roadmap.md)

This page explains the problem the project solves. It assumes no electronics or algorithms
background; if you already know PCB design, skip to [How the router works](2-how-it-works.md).

---

## What a printed circuit board is

A **printed circuit board (PCB)** is the green (or blue, or black) board inside almost every
electronic device. It does two jobs:

- it **holds the components** (chips, resistors, connectors) in place, and
- it **wires them together** with thin strips of copper printed on its surface.

Boards are made in **layers**. A simple board has copper on the top and the bottom (2 layers);
a computer motherboard may have 8, 12 or more copper layers stacked inside the board, separated
by insulating material.

A few words come up again and again:

| Term | Meaning |
|---|---|
| **Pad** | A small copper area where a component's pin is soldered. |
| **Net** | A set of pads that must all be electrically connected, e.g. every pin that needs `GND` (ground). A board has tens to thousands of nets. |
| **Track** (trace) | A strip of copper on one layer that carries a connection from place to place. |
| **Via** | A small plated hole that connects a track on one layer to a track on another. |
| **Clearance** | The minimum gap allowed between copper of *different* nets. Closer than that and the board may short-circuit or be impossible to manufacture. |
| **Design rules** | The board's track widths, clearances and via sizes. Different groups of nets (**net classes**) can have different rules; power nets usually get wider tracks, for example. |
| **Ratsnest** | Straight "rubber band" lines showing connections that still need to be routed. |
| **Copper pour / zone** | A large filled area of copper, typically ground, that connects many pads at once. |

## What routing is

Once the components are placed, every net has to be turned into real copper: tracks that join all
of its pads, switching layers through vias where needed, without ever coming closer than the
clearance to any other net's copper. Doing this is called **routing**.

![StickHub, a fine-pitch USB hub, routed by this project](images/StickHub_after.jpg)

*A USB hub board routed by this project. Each colour is a copper layer; the tracks squeeze between
pads only 0.5 mm apart, with 0.15 mm minimum spacing.*

Routing by hand is a large part of a PCB designer's work. An **autorouter** does it automatically.

## Why it is hard

At first glance routing looks like "draw a line from A to B", but three things make it hard:

1. **Everything competes for the same space.** Every track is an obstacle to every other net. A
   route that is perfect for one net can make three others impossible.
2. **Order matters, and there is no right order.** If nets are routed one after another, the first
   ones get the best paths and the last ones are left with whatever is left over. Changing the order
   changes the result, often a lot.
3. **The search space is enormous.** A 100 x 70 mm board at a 0.1 mm grid with 6 layers has over
   4 million positions a track could pass through, and hundreds of nets each need their own path
   through them.

Finding a guaranteed-best answer is out of reach (the problem is NP-hard). Practical autorouters use
clever heuristics instead, and the good ones let nets **negotiate**: route everyone, see who is
fighting over which space, make contested space more expensive, and try again. That is the approach
this project uses; the next page explains it.

## Where the GPU comes in

Almost all of an autorouter's time goes into one operation: **path search**, "find the cheapest way
from this pad to that one through the free space". A router performs thousands of these searches,
and each one examines up to millions of grid positions.

A graphics card (GPU) has thousands of small processors. It can look at many grid positions at the
same time and run many searches side by side. This project moves the path search onto the GPU while
keeping the rest of the router on the CPU. [GPU acceleration](3-gpu-acceleration.md) explains how.

## What this project does, in one paragraph

GPU_Autorouter reads a KiCad board file with parts placed and nets defined. It lays a fine grid over
the board and marks where copper may not go, respecting each net's design rules. Then it routes
every net, lets the nets negotiate for contested space over several passes, and finishes with a
strict pass that guarantees no clearance violations. It checks the result with an independent
checker and shows it in a desktop app, or writes before/after pictures from the command line. The
path searches run on an NVIDIA GPU when one is present.

---

Next: [2. How the router works →](2-how-it-works.md)
