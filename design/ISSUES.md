# Weak points we already see

Observations, not solutions. The numbers are the screens where each one shows.

## Finding the way

- The first screen (01) does not say what heapRay is for, or what will happen after Run. The only hint is small text at the very bottom.
- After a run (08) the learner lands on step 1 of thousands, usually an instruction fetch, which is not an interesting one. Nothing suggests where to go.
- Zooming is how you see inside caches, TLBs and RAM, but only a grey line under the map mentions it. There is no zoom control, only "fit".
- Right click and F8 in the editor (04) are powerful and invisible.
- "Show the page walk" appears only in the step's description, or by choosing "page walk" in a menu.

## Too much at once

- Compiler, compiler options, what to record and program arguments are on screen from the first second (01). A beginner needs none of them.
- Five rows of controls come before the content of the Map tab: menu, run bar, tabs, step controls, timeline (09).
- The step's description can hold seven kinds of information in one column of similar text (09, 14). At 1280x800 it no longer fits.

## The map

- With the whole machine in view, the labels inside the boxes are about 8 pixels high (09). On a projector they cannot be read.
- Seven idle cores take most of the space, and the active one is as small as the others.
- The page-walk panel covers the cores, which are the thing it explains (16).
- The line of travel crosses labels and the words "page walk" (09).
- A step lights up several things in the same red: the caches that missed, the path, RAM, the bus. The order in which they happened is not shown.
- Zoomed in, the path and its dot become a line across the screen with no beginning or end (13).
- The storage box never takes part in anything.

## Reading

- Stepping into library code leaves the source panel with "Cannot read ..." or with a library header, full of unfamiliar code. (No screen; it happens when stepping by instruction.)
- With containers such as `std::vector`, the variable list fills with names that are not the learner's: `this`, `__n`, `__a`. (No screen.)
- The source panel is narrow: long lines are cut (09).
- Long lines in the step's description are cut too (14, "To make room, it pushed out").
- Some wording is still technical: "Instruction fetch", "set", "way", "dirty", "iTLB".

## Growth

- Over the target, the answer is one red line among seven lines of text (22). The two charts and the table have equal weight, although the steps matter far more often than the memory.
- The empty states (19, 20) are a large blank area with one grey line.

## Faults in the program, not in the design

Found while making this package. They will be fixed separately.

- In the RAM view, a large global array is listed under "big blocks, other data" instead of with the program's own memory (14, 15).
- A program opened again from disk has lost the text it was given to read.
