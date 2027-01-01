# Timing with wires

`make timing` counts cell delays only. `make pnr` places and routes the three largest blocks on ASAP7 (an open
7 nm library) with OpenROAD and measures them again with their wires, clock tree and register setup times.

The target is 2,773 ps on ASAP7. At an assumed 1.5 times speed-up that is 541 MHz on a 2 nm-class process, the
pixel clock of a 2560 x 1600 screen at 120 Hz.

| Block | Cells | Cell area | Shortest period, cells only | with wires | Clock on 2 nm-class | Spare |
|---|---|---|---|---|---|---|
| Shader core (one of eight, with its divider, root and logarithm) | 55,651 | 6,849 um2 | 1,772 ps | 2,329 ps | 644 MHz | 16% |
| Rasteriser (with 24 multipliers and 63 dividers) | 287,795 | 41,149 um2 | 1,940 ps | 2,568 ps | 584 MHz | 7% |
| Ray tracer | 401,358 | 55,777 um2 | 1,679 ps | 2,618 ps | 573 MHz | 6% |

Wires add 31% to 56% to the cells-only figure. Hold times are met in all three.

## What was measured

- Each block alone, flattened: mapped to cells, a floorplan at 45% density with a power grid, placement, sizing
  and buffering, a clock tree, timing repair, global routing, and timing from the global routes' lengths.
- Typical corner (TT, 0.7 V, 25 C), regular-threshold cells only.
- Every port is given a fifth of the period outside the block, on each side.
- The shader core's two memories (1,024 x 64 and 256 x 128) are ports: read data is assumed to arrive a fifth of
  the period after the clock.

## What was not

- **Detailed routing of the three blocks.** It ran on one 3,224-cell multiplier, which finished with no design-rule
  violations and a period 5 ps shorter than its global-route estimate. The shader core (`--route`) was tried twice and ran
  out of memory both times on a 15 GB machine, 70% of the way through its first pass; it needs a larger one.
- **The GPU as one piece.** Wires between blocks, the other blocks (all much smaller), and the 2 MB memory are not in it.
- **Slow corner, voltage drop, crosstalk, ageing.** A slow-corner signoff usually costs more than the 6% that is spare.
- **The 1.5 times speed-up from ASAP7 to a 2 nm-class process** is an assumption, not a measurement.

## What it took

The first runs missed the target: the rasteriser by 0.68 ns and the ray tracer by 0.5 ns and more. Four changes,
each checked against the 27 stored pictures of `make test` (still identical to the bit):

1. **Ray tracer:** every multiplication, three-term sum and 128-bit comparison is a step of its own with registers
   after it, in the triangle test (4 steps became 9), the box test (1 became 4) and the reflection (1 became 2).
2. **Rasteriser, lanes:** each lane of a span takes two steps, not one: coverage and signs, then the weighted sums
   and the start of its dividers.
3. **Rasteriser, multipliers:** each of the 24 keeps its own copy of `start` and takes its operands from registers
   a clock later. One `start` wire loading 5,800 registers across the block was the slowest path.
4. **Rasteriser, mip level:** the level of a span is worked out in a step of its own.

The cost is clocks: the demos take 21% to 43% more than before any of this work (the first rewrite cost 8% to
19%), most where rays are traced.

## Lessons

| What went wrong | Lesson |
|---|---|
| The first routed rasteriser was 0.68 ns late, and its worst path ran through 50 buffers in a row | ABC buffers a netlist without knowing where anything is. It drove one net of thousands of loads with a chain. Leave buffering to the placer. Removing ABC's buffering alone recovered 0.7 ns. |
| OpenROAD-flow-scripts' own ABC recipe was 1 ns slower on this block than the plain one | A recipe tuned on other designs is a starting point. Measure both. |
| Cells-only timing said 2.1 ns; the same block with wires said 3.4 ns | Cells-only timing misses fan-out entirely. A control signal that reaches thousands of registers costs a nanosecond by itself once it has to be wired. |
| Two runs of the same rasteriser differed by 200 ps after a change of register names only | A result within 200 ps of the target is not a pass. Keep changing the design until the margin is larger than the noise. |
| Timing-driven placement of 400,000 cells ran past an hour on two processors | Large blocks are placed for wire length and sized once afterwards: 20 minutes. |
| Detailed routing of a 52,000-cell block needs more than 15 GB | Find out what a step costs on a small block first: the 3,224-cell multiplier took six minutes to route, which already said the large blocks were out of reach here. |
| Two large blocks at once ran out of memory and one was killed without a message | 8 GB each. One at a time, and write the reports before the long steps. |
| `initialize_floorplan` and `make_tracks` crash in the `openroad` Python package | Their Python equivalents work. The script calls those, and runs the Tcl one command at a time so the log shows where a run stopped. |
| A wait loop read the log of the run before | Remove old results before starting a run that will write them. |
