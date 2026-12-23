# The screens

In the order a learner meets them. Pictures are in `screens/`.

Always there: the menu bar with the program's folder, the run bar (Run, Compile, compiler, compiler options, what to record, program arguments, and `n` when the program uses it), the three tabs, and one status line at the bottom.

## Code tab

**01-first-opening.png** (also `-small`). What someone sees the very first time: the Hello World example, ready to run. The only guidance is the status line at the bottom.

**02-examples-menu.png**. The examples, each with a tooltip saying what to look for. This is the main way to find out what heapRay can show.

**03-several-files.png**. A program of two `.cpp` files and a header. The list on the left shows what is compiled together. Below: the compiler's messages, what the program prints, what it reads.

**04-editor-right-click.png**. Right click on a name: follow it on the map, or measure how the function grows. F8 does the first. Nothing else on the screen mentions these two actions.

**05-compile-errors.png** (also `-small`). Three mistakes. Each message keeps the compiler's words in red, with a hint in plain words under it. Clicking one goes to the line. After an error, the Map tab is disabled.

**06-unsaved-changes.png**. Closing with unsaved changes.

**07-open-dialog.png**. Opening a program: browse to a folder, or type a path.

## Map tab

Left to right: the code that ran, with how many instructions ran on each line; the map; what this step did, in words; the variables that can be followed. Above: the step controls and a timeline of the whole run, where taller and redder means slower. Below: totals so far.

**08-map-after-run.png**. Where Run leads: the first step of the program. The learner has to work out what to do next.

**09-map-ram-access.png** (also `-small`). The key picture. The program writes `grid[0][0]`, which is in no cache. Boxes outlined in red were searched without success; the dot travels from RAM to the core. The timeline shows the example's lesson: the first part of the run is slow (red), the rest is quicker.

**10-map-step-by-menu.png**. What one step means: a line of code, an instruction, a load or store, a cache miss, a RAM access, a page walk.

**11-map-follow-variable.png**. Following `x`. Blue outlines mark the caches that hold it now, blue marks on the timeline its accesses, and the arrows in the list jump between them.

**12-map-cache-closer.png**. Zoomed on one core. Each cell of a cache is one line of memory: brighter is more recent, purple is changed and not yet written back, white outlines mark this access.

**13-map-tlbs.png**. Closer still: the TLBs, which remember where pages are in RAM.

**14-map-ram-pages.png**. Zoomed on RAM: one cell for each 4 KiB page the program has used, and the memory sticks. Which stick holds the data cannot be known, hence "for illustration".

**15-map-page-tooltip.png**. Pointing at a page says what it holds.

**16-map-page-walk.png** (also `-small`). The page-walk panel: an address is cut into five numbers, and each one picks an entry in a table. Here the first three were remembered and only the last was read.

**17-map-crash.png**. A program that followed a null pointer. The map opens on the instruction that crashed, with the reason on the right.

**18-map-code-changed.png**. The code was edited after the run. The map still shows the old run, and says so in the status line.

## Growth tab

**19-growth-empty.png**. Before anything is compiled. This program reads its size from the keyboard, so the tab offers to type `{n}`, which stands for each size.

**20-growth-no-n.png**. This program has no size to change, so there is nothing to measure. The tab explains it and gives a line of code to add.

**21-growth-measuring.png**. Measuring: points appear one by one.

**22-growth-over-target.png** (also `-small`). Bubble sort, expected to be O(n log n): it is not. The sentence at the top is the answer; charts and table are the evidence.

**23-growth-on-target.png**. The library's sort, with the same expectation: on target.
