# Timing with wires

`make timing` counts cell delays only. `make pnr` places and routes the three largest blocks on ASAP7 (an open
7 nm library) with OpenROAD, then places the whole GPU around them, and measures again with wires, clock tree
and setup times.

The target is 2,773 ps on ASAP7. At an assumed 1.5 times speed-up that is 541 MHz on a 2 nm-class process, the
pixel clock of a 2560 x 1600 screen at 120 Hz.

## Results

Shortest clock period, and the clock that gives on a 2 nm-class process at 1.5 times.

| | Typical corner | Slow corner | Slow corner, fastest cells |
|---|---|---|---|
| Shader core (one of eight) | 2,455 ps, 611 MHz | 3,538 ps, 424 MHz | 2,436 ps, 616 MHz |
| Rasteriser | 2,567 ps, 584 MHz | 3,689 ps, 407 MHz | not run |
| Ray tracer | 2,772 ps, 541 MHz | 3,982 ps, 377 MHz | not run |
| **Whole GPU** | **2,781 ps, 539 MHz** | **3,997 ps, 375 MHz** | not run |

- **At the typical corner the whole GPU reaches the screen's clock with nothing to spare** (8 ps short, well inside
  the 200 ps that one run differs from the next).
- **At the slow corner it is 1.44 times slower: 375 MHz.** A chip is sold on its slow corner. As built, with
  regular cells, that is 2560 x 1600 at about 83 Hz, not 120.
- **Faster cells close most of that gap** on the one block tried: the shader core in super-low-threshold cells at
  the slow corner matches regular cells at the typical corner. They leak far more; the two large blocks were not run.

Corners: typical is TT, 0.70 V, 25 C; slow is SS, 0.63 V, 100 C. Regular cells are RVT, the fastest SLVT.

## What was measured

- **Blocks**, each alone and flattened: mapped to cells, a floorplan at 45% density with a power grid, placement,
  sizing and buffering, a clock tree, timing repair, global routing, and timing from the global routes' lengths.
  Every port is given a fifth of the period outside the block. Each block is then written out as a macro: its
  outline and pins, and its timing as seen from outside.
- **The whole GPU** (`synth/asap7_top.py`): those macros (the shader core eight times) and the 2 MB memory placed
  by hand on a die of 1.29 x 1.31 mm, and the rest of the GPU, 218,000 cells, placed around them with a clock
  tree balanced against the delay of the clock inside each macro, and timing repaired. The period in the table is
  the worst path between the GPU's own registers, blocks and memory.

## What was not

- **A real memory.** No 7 nm memory compiler is open. The 2 MB memory is a stand-in: 0.85 x 0.85 mm, scaled from the
  platform's FakeRAM macros, with an assumed 400 ps from clock to data (680 ps slow). A real 2 MB memory read in
  one clock at this speed is unlikely; expect to split it or give reads a second clock.
- **Global routing of the whole GPU.** It needs more than the 15 GB this was run on (tried three times). Top-level
  wires are estimated from the placement. The top level also has no power grid: the platform's does not build
  around these macros.
- **Detailed routing** of anything but one 3,224-cell multiplier, which finished with no violations and 5 ps
  faster than its estimate. The shader core ran out of memory twice.
- **Paths to the GPU's ports.** With a fifth of the period assumed outside, the framebuffer write data misses by
  1.8 ns and the register read data by 0.2 ns. Both leave the die on long wires that timing repair did not
  buffer. They depend on where the ports go and what is outside, and are reported apart.
- **The 1.5 times speed-up** from ASAP7 to a 2 nm-class process is an assumption. Voltage drop, crosstalk and
  ageing are not modelled.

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
5. **Reset and settings:** the ray tracer, rasteriser and shader cores each keep their own copy of reset and of
   the window and target sizes. In the whole GPU these arrived over a millimetre of wire and were 0.2 to 0.9 ns late.

The floorplan mattered as much: with the shader cores in a corner, memory reads to them were 0.24 ns late; under
the memory's pins they meet.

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
| The whole GPU missed by 6 ns at first, on one wire from the memory | A macro with no drive strength in its timing model is not buffered by the first sizing pass. Timing repair fixed it; look at the path before believing the number. |
| Every output of the whole GPU was 0.85 ns late | Ports were timed against the clock at the die's edge while everything inside sat 0.85 ns down the clock tree. Time ports against the clock where it arrives. |
| Global routing the whole die ran out of memory, with and without its pin-access step | A 1.3 mm die with macros blocking seven layers is a different size of problem from a 0.3 mm block. Stop at placement and say so. |
| Routability-driven placement of the top level undid its own work for half an hour | Most of the die is macro. Plain placement finished in ten minutes. |
| The slow corner is 1.44 times slower than typical, not the 10-20% a margin would cover | "6% spare at typical" said nothing about the corner a chip is sold on. Measure the slow corner before quoting a clock. |
| A wait loop read the log of the run before | Remove old results before starting a run that will write them. |
