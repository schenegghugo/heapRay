# heapRay roadmap

## The goal

A learner writes a tiny C++ program (Hello World is enough), compiles it and runs it from a
minimal IDE. Then they explore a **2D map of their own machine**: CPU package, cores, the
caches of each core, the shared L3, the memory controller, DIMMs, storage. They zoom in and out
through layers of detail and follow what the program did, one step at a time:

- where `"Hello World!\n"` lives (a read-only segment of the executable, mapped into memory),
- which instructions touched it, which cache lines they pulled in, what missed and went to RAM,
- the `write(1, ..., 13)` system call that hands the bytes to the kernel,
- and how much happened *before* `main` (the dynamic loader, libc start-up) compared to after.

"Follow a variable" means: choose `x` in the editor and see every load and store of `x`, and
where its cache line was at each moment.

## Pipeline

Each stage writes a versioned binary file, so stages can be tested on their own and a run can
be replayed without running the program again.

```
hello.cpp ──compile (-g)──▶ hello                                   user's own compiler
hello ──heapray-trace (DynamoRIO)──▶ run.hrt                        M2  what executed
machine ──heapray-probe──▶ machine.hrm                              M1  what hardware
hello (DWARF) + run.hrt ──heapray-explain──▶ names for addresses   M3  what it means
machine.hrm + run.hrt ──heapray-sim──▶ run.hre                      M4  what the caches did
hwbench ──▶ measured latencies into machine.hrm                     M5  how long it took
heapray-studio (Vulkan + Dear ImGui): editor, build/run, map,       M6 to M10
timeline, follow-a-variable
```

| File   | Contents                                                                                         |
|--------|--------------------------------------------------------------------------------------------------|
| `.hrm` | Machine model: tree of components, links between them; every value tagged with its source      |
| `.hrt` | Trace: process, modules (path, base, size), threads, instruction/load/store records, syscalls, memory regions (start-up snapshot, then every map, unmap and protect) |
| `.hre` | Simulated events, aligned with the trace's refs: where each access was served from (L1, L2, L3, another core, RAM), TLB hit or page walk, evictions, a summary |

## Milestones

### M1: hardware discovery (done)
`heapray-probe` → `.hrm`, from sysfs, procfs, cpuid and SMBIOS.

### M2: tracer (done)
A DynamoRIO client (`libheapray_client.so`) records every executed instruction (pc, length),
every memory operand (address, size, read or write), module loads and unloads, thread start and
end, and system calls with their arguments and results. For `write`, it also saves the first
bytes written. The `.hrt` reader has no DynamoRIO dependency, so the simulator and the viewer
can link it.

Memory regions (done, `.hrt` version 2): the client snapshots `/proc/self/maps` at start-up,
without DynamoRIO's own memory, then records what each successful `mmap`, `munmap`, `mprotect`,
`mremap` and `brk` changed. The reader's `MemoryMap` replays them, so any address at any moment
is stack, brk heap, anonymous mmap, a mapped file or a kernel page (vdso); with the module list
and the protection, image code, read-only data and data/bss are told apart. Details:
- DynamoRIO emulates `brk` and reserves the space after the program's data; the client drops
  that reservation from the map at the first `brk`, so the map looks as it would without it.
- The kernel grows the main stack without a syscall: `MemoryMap::find` counts addresses up to
  8 MiB (the default `RLIMIT_STACK`) below a grows-down region as part of it.
- DynamoRIO reports a library after the loader has already read and relocated it, so a tool
  that streams a trace should decide "is this region part of a module" at the end.
- Not followed: `shmat`, and SysV shared memory in general.

Filters (done, `.hrt` version 3): `heapray-trace --from main` records from the first time
`main` runs (`module!symbol` for a library function); `--modules hello,libc` records only the
instructions of those modules, with their loads and stores. On Hello World, `--from main` takes
the trace from 59 MB to 122 KB (98% of all instructions run in `ld.so` before `main`), and with
`--modules hello` as well, to 5 KB. Details:
- Module, thread and region records are always kept, so the address space is complete; syscall
  records are kept whoever makes the call (the `write` is made by libc).
- Before the start symbol the buffers are filled and thrown away: start-up runs as slowly as
  without the filter, but the trace starts exactly at the symbol's first instruction. Switching
  instrumentation on later (drbbdup, or flushing the code cache) would make start-up faster.
- IFUNC symbols (`strlen`, `memcpy`, libm functions) are refused: their address is the
  resolver, which the loader runs during relocation.
- `--from SYMBOL --until-return` ends the program when that first call returns (M9).
- Not yet: one-off windows.

Packed refs (done, `.hrt` version 4): each instruction, load and store record is delta-encoded
(`include/heapray/trace_pack.hpp`): one header byte, plus a varint only when the pc is not the
expected one or for the distance to the previous data address. Each record of up to 4096 refs
decodes on its own. Measured: Hello World 1.8 bytes per record instead of 16 (59 MB to 6.7 MB),
`std::sort` of 200,000 ints 1.5 bytes per record (43.7 million records in 64 MB). No slower to
trace.

Possible later, when a real need shows up:
- A general-purpose compressor (zstd) on top of the packed records: likely another 2 to 4 times.
- An index of record offsets, so the viewer can seek in a large trace without reading it all.

### M3: symbolization (done, first version)
For any load or store: "this is `x` in `main`, line 7". `heapray-explain run.hrt` lists them;
`--var x` follows one variable, through pointers into other frames too.

- **Tracer (`.hrt` version 5)**: call and return instructions are marked; the Start record
  holds the stack pointer; `malloc`, `calloc`, `realloc` and `free` are wrapped with `drwrap`
  (operator new and delete go through them) and written as Alloc and Free records, from the
  start of the run whatever the filters. Only the outermost call of a thread counts, told
  apart by the stack pointer: glibc's `free` tail-jumps back into its own entry the first time.
- **Symbolizer (`libhwsym`, `include/heapray/symbols.hpp`)**: libelf and libdw, not libdwfl,
  so nothing is fetched from debuginfod; separate debug info is read from
  `/usr/lib/debug/.build-id` when installed. Functions (DWARF, else `.symtab`/`.dynsym`, PLT
  stubs as `puts@plt`), source lines, globals and static locals (`DW_OP_addr` and DWARF 5's
  `DW_OP_addrx`; GOT slots as `puts@got`; ELF object symbols for modules without DWARF),
  locals and parameters with scope and location-list ranges, type names, and member paths
  (`g_points[2].y`). A frame base that is a register (Clang's `rbp`) is related to the CFA
  through `.eh_frame`. For code inlined from headers at `-O2`, `user_line()` gives the call
  site in the enclosing function's source (indexed by heapRay: `dwarf_getscopes` can lose the
  subprogram).
- **Explainer (`include/heapray/explain.hpp`)**: streams a trace, rebuilds each thread's call
  stack (a call's store is the return address slot, 8 bytes below the callee's CFA; a frame
  ends when execution reaches its return address), tracks live heap blocks with the line that
  allocated them (the first return address up the stack with a source line), and names every
  access: global, local of frame N, heap block + offset, return address, stack frame, region.

Measured: `std::sort` of 200,000 ints at `-O2`, 8.3 million accesses explained in 15 s.

Known limits:
- With `--modules`, a function entered from code that is not traced (a callback from `qsort`,
  a thread's start routine) has no known frame, so its locals are shown as stack memory.
  `--from` gives the first frame.
- Heap blocks have no type (malloc returns plain bytes): offsets, not member names. Placing a
  type on a block from `new T` is future work.
- Not followed: `aligned_alloc`, `posix_memalign`, `memalign`, allocators built on `mmap`.
- Thread-local variables are not named; names are not qualified by namespace or class.
- Locals in registers are never in memory, so never seen; that is most locals at `-O2`.

### M4: cache, TLB and RAM simulator (done, first version)
`heapray-sim [--machine me.hrm] [-o run.hre] run.hrt` replays a trace against a machine model
(`libhwsim`, `include/heapray/cachesim.hpp`; the model is described at the top of that header).

- **Caches**: built from the `.hrm` of the core the thread runs on: L1d, L1i, L2, the shared L3,
  with their real line size, sets and ways. LRU, write-back, write-allocate. A line that spans
  two cache lines (or a 64-byte vector store) touches both.
- **Inclusion per vendor** (inferred, `--l3` overrides): AMD Zen: L2 includes L1, L3 is a victim
  cache (filled by L2 evictions, a hit moves the line back to L2). Intel: inclusive L3 (its
  evictions remove the line from every core above).
- **Physical memory**: each virtual page gets a frame on first touch, from a seeded pseudo-random
  permutation of the machine's RAM size, so caches are indexed by physical address and page
  colouring conflicts happen as they would (`--seed`).
- **TLBs and page walks**: L1 and L2 TLBs (4 KiB pages) from cpuid; a miss walks the 4-level
  page table, skipping levels found in page-walk caches (32 entries each: assumed), and the
  walker reads each entry through L2/L3/RAM like a load.
- **Threads** go to distinct cores from `--core`; a store invalidates other cores' copies, and a
  miss can be served by another core's cache.
- **`.hre`** (`src/sim/events_format.hpp`): the caches; one outcome byte per ref (level, TLB
  result, split), run-length encoded; evictions (cache, line, dirty, back-invalidation,
  coherence); page walks with where each of the 4 entries was found; a summary. From about
  1 byte per ref (a miss-heavy stream: evictions dominate) to 1 per 9 (`std::sort`).
  `load(Events&, path)` reads one.
- The tool prints where fetches, loads and stores were served from, TLB results, RAM traffic
  and per-cache hit rates. Without `--machine`, it probes the machine it runs on.

Measured: the `std::sort` trace (44 million refs) in 18 s, a 5 MB `.hre` for a 64 MB `.hrt`.

Not modelled (written into every `.hre` for the viewer to show): hardware prefetchers (streaming
code misses far less on real hardware), out-of-order and speculative execution, store buffers,
timing (M5), huge pages, DRAM channels and banks, SMT siblings sharing a core's caches.

### Complexity, measured against a target (done, first version)
For learners: "is my code the O(n log n) I meant?" `heapray-complexity --function F --target
SHAPE [--memory SHAPE] -- ./prog {n}` (`libhwcomplexity`, `include/heapray/complexity.hpp`).

- Runs the program under the tracer at several sizes (`{n}` in its arguments, and
  `HEAPRAY_N`), from F's first call (`--from F`) to its return (calls and returns balanced from
  its entry).
- **Time** = instructions executed in F and what it calls: deterministic, so the curve is clean
  at small n, unlike wall-clock time. **Memory** = extra memory: peak of the heap blocks F
  allocated and still held, plus its deepest stack; F's input is not counted.
- Fits `a + b·f(n)` per shape (weighted for relative error), picks the closest, preferring the
  simpler shape when a more complex one is barely closer. Prints the per-size table with the
  ×ratio per step, the fitted formula (`about 2472 + 0.38 × n steps`: a large fixed part
  explains why doubling n less than doubles the total), the verdict against the target, and
  what code with that shape usually looks like.
- Default sizes: 6 doublings from a base chosen by the target. It predicts each next run from
  the last growth and stops before going over 300 million steps, adding smaller sizes instead.

Known limits: F's first call only; one thread; F must not be inlined (`-O0` or `noinline`);
overloaded or template functions are found by their plain name, first match (give the mangled
name to choose one; the studio does).

### M5: hwbench (done, light)
heapRay is for understanding, not for exact numbers, so M5 stays small.
`heapray-bench [--machine me.hrm] -o me.hrm` (`libhwbench`, `include/heapray/bench.hpp`):

- **Clock**: a chain of dependent additions (one cycle each), after a warm-up: the busy clock,
  turbo included. Saved as `CoreInfo::measured_ghz`.
- **Latency**: pointer chasing over a random cycle of cache lines (loads cannot overlap and
  prefetchers cannot guess), in a buffer of half of each data cache, and 4× the last cache for
  RAM, on huge pages so TLB misses stay out. Saved as `latency_ns` and `latency_cycles` on each
  cache and on RAM, tagged `measured`. `.hrm` version 2; version 1 files still load.
- On the 5800X3D: L1 4 cycles, L2 13, L3 64, RAM 87 ns (345 cycles), in 4 seconds.
- `heapray-sim` uses them: "where the loads and stores waited", level by level, assuming each
  waits its full latency with no overlap (typical values when not measured). The stream test
  shows RAM serving 4.5% of the accesses but 63% of the waiting.

Not done (not needed for learning): bandwidth per link, per-core differences, a timing model
with overlap.

### M6: viewer (done, first version)
`heapray-view [--machine me.hrm] run.hrt`: Vulkan + GLFW + Dear ImGui 1.93.1 (vendored in
`third_party/imgui`, unmodified). Its model is a library without GUI, tested on its own:

- **`Replay`** (`include/heapray/replay.hpp`): opening a trace runs the explainer and the
  simulator once and keeps, per ref, the outcome, source line, function, "what it touched" and
  the variable or heap block (to follow). Seeking restores the nearest simulator snapshot
  (every 4096 refs, only valid lines, within 512 MiB) and simulates forward: going back a step
  is instant. Tested: seeking anywhere, in any order, gives exactly the caches of a fresh run.
  Traces over 50 million refs are refused with a hint (`--from`, `--modules`).
- **`layout_machine`** (`include/heapray/map_layout.hpp`): package with cores (L1d, L1i, L2
  inside), the shared L3 under them, the memory bus down to RAM, storage beside it.

The window: toolbar (step back and forward by source line, instruction, load or store, cache
miss or RAM access; play at 1 to 500 steps per second; Left/Right/Space/Home/End), a timeline of
the whole run (each pixel column coloured by its slowest access, system calls ticked), the
source with instructions run per line (click a line to go to its next run), the map, the step
in words (what was touched, where it was found and how many cycles that costs, the page walk,
the lines evicted, the bytes of a `write`), the variables to follow (the program's own first),
and running totals by level with the waiting they cost.

On the map, the access travels along the wires from where it was found (RAM row of its region,
memory bus, L3, L2, L1) to the core; levels it missed are outlined in red. Zooming into a cache
shows its sets and ways: recent lines brighter, dirty lines purple, the accessed line and set
outlined; hovering a line names the variable in it. A followed variable outlines every cache
holding it.

`--screenshot FILE` renders without a window (offscreen Vulkan, GPU or llvmpipe) to a PNG:
used by the `view_screenshot` test, and handy to check the screens.

Known limits: the source view shows one file at a time; opening a run of millions of steps takes
a while (5 million: about 20 s). DIMMs, pages, TLBs and page walks came with M10.

### M7: studio (done, first version)
`heapray-studio [program.cpp]`: one window with a Code tab and a Map tab (the viewer of M6). Run
(F5) saves, compiles with the chosen compiler and options, runs the program under the tracer
and opens the map. Its model is a library without GUI (`hwstudio`,
`include/heapray/studio.hpp`), tested on its own:

- **`Session`**: compile, run, open the trace (on another thread), never blocking the window.
  `Process` runs the children in their own session, so Stop ends them all. The program writes
  to a pseudo-terminal, so libc sends each line as it is printed, as in a real terminal (with
  a pipe, all of Hello World's output would leave at exit).
- **Compiler messages** (GCC, Clang, the linker) are parsed, shown on their line in the editor,
  with a hint in plain words for common mistakes. Warnings are listed once there are no errors.
- **Endless loops** are stopped at 256 MB of trace. **Crashes** are opened at the last step; when
  the last access had no memory behind it, or was not allowed, the viewer says so
  (`Replay::refused`) instead of showing a trip to RAM.
- **Editor**: ImGuiColorTextEdit 1.93.1 (the maintained goossens fork, vendored unmodified in
  `third_party/ImGuiColorTextEdit`). F8, or a right click, follows the variable under the cursor
  on the map. Unsaved changes are asked about; a file changed by another program is loaded
  again, or asked about if it was also changed here.
- **Examples** (Hello World, variables and pointers, rows or columns first, a vector that grows);
  new programs are saved in `~/heapray`.
- The map keeps the code as it was when it ran, and says when the editor has moved on.

`--run --screenshot FILE` does a whole run without a window; `studio_ui_tests` drives the window
with simulated keys.

Known limits: what the program reads is typed before the run, not during it; the trace is opened
when the program has ended.

### M8: programs with several files (done)
A folder is a program: every `.cpp`, `.cc` and `.cxx` directly in it is compiled together, and its
headers are listed beside them. Subfolders are not compiled. A single file still opens alone.

- `Project`, `Document` and `Settings` (`include/heapray/project.hpp`) hold the file logic, without
  a GUI. The Code tab has a file list and one tab per open file; files can be added, renamed and
  deleted (asked first). Run saves them all.
- Compiler messages open the right file. Linker messages are explained too: two `main`s in one
  folder, a function defined in a header without `inline`, a definition missing from the folder.
- F8 works from any file, on members too (`count_` follows the object it is in).
- The compiler, its options, the record choice and the last program are remembered in
  `$XDG_CONFIG_HOME/heapray/studio.conf`. Command-line options win, and are not saved.
- Each new program and example has its own folder in `~/heapray`. New example: a stack in two
  files and a header.

### M9: complexity in the studio (done)
The **Growth** tab: choose a function (from the list, or right-click its name in the editor) and
the shape you expect, then Measure. Two charts (steps, extra memory) show the points, the closest
curve and the target; under them, the numbers and a verdict in a sentence. *See it on the map*
runs it once at a small n and opens the map where the function starts.

- `{n}` in the arguments or in the input box is the size; or the program reads `HEAPRAY_N`. When it
  does neither, the tab says so and offers the change, instead of reporting a false O(1).
- `ComplexityStudy` and `judge` (`include/heapray/complexity.hpp`) do the work for both the studio
  and `heapray-complexity`, without blocking the window.
- `Symbolizer::functions_of` lists the functions of the program's own files. They are measured by
  mangled name, so overloads and templates can be told apart.
- Runs stop when the function returns (`--until-return`), and resolve library functions before
  `main` (`LD_BIND_NOW`): otherwise the dynamic linker's stack was counted as the function's own,
  by an amount that changed from run to run.
- New example, `sorting`: a bubble sort and `std::sort` on the same numbers.

Known limits: as for `heapray-complexity`. In the studio a study stops growing n at 20 million
steps or after a run of 15 seconds, so slow shapes get fewer sizes (bubble sort: 4).

### M10: the deeper map (done)
Zooming into a box shows its inside, as caches did already.

- **RAM**: one cell for each 4 KiB page the program has used so far, the program's own first. This
  step's page is outlined, and the followed variable's pages are blue. Point at one to see what it
  holds.
- **Memory sticks**, by channel, when the machine model has them (reading them needs root; the map
  says how). Which stick holds an address cannot be known: the one outlined is marked "for
  illustration", and the step's text never names one.
- **TLBs**: in each core, as grids of the pages they remember.
- **Page walks**: a panel cuts the address into its 4 table indexes and offset, and shows where each
  table entry was found, or that the page-walk cache remembered it. *Step by: page walk* goes from
  one to the next.

`Simulator::set_walk_hook` and `frame_of`, `Replay::walks_at` and `pages_before` give the data; the
drawing is in `tools/viewer/map.cpp`. `--focus` also takes `tlb`, `dimm` and `walk`.

Known limits: physical addresses are simulated; NUMA nodes share one RAM box; DRAM banks and rows
are left out on purpose.

### The new look (done)
A design review (the package that was sent is in `design/`) came back with 44 changes and a new
style: black, flat, one accent colour. What changed for the learner:

- **Map**: the core that runs the step is drawn large and the others as small tiles. The search is
  numbered: "1 not here, 2 not here, 3 found here". Only data from RAM is red. Click a box to look
  inside, Esc to come back. Each step opens with its answer; the rest is folded. *Next slow access*
  (Tab) jumps to the next access that had to leave the core. A crash is drawn on the map.
- **Code**: an introduction until the first run, hints before the compiler's own words, numbered
  errors, a missing `;` shown where it belongs, and the options under *Build settings*.
- **Growth**: the verdict first, then a chart of what each doubling of n did.

The colours are in `tools/viewer/style.hpp`, the shared widgets in `tools/viewer/widgets.hpp`.
The level colours (L1, L2, L3, other core, RAM) mean nothing else anywhere, and colour never says
something alone. The `design_shots` target retakes every picture, at 1600x1000 by default; look at
1280x800 too.

### M11: the helper (done)
Says if what happened was normal, and what in the program is worth changing. It never guesses:
"avoidable" needs proof from the run.

- **On each slow step**: normal (first use, a line put to good use, a shared value), it depends
  (more memory used since than the cache holds, a full set), or avoidable (a loop against memory
  order, false sharing). A loop's order is judged by simulating the same accesses again, sorted.
- **A list of flaws**, in the Code, Map and Growth tabs: needless copies, loops against memory
  order, vectors that grow step by step, `new` without `delete`, a block asked for again and again,
  false sharing, `std::endl` in a loop. Each has its line, its cost in this run, and the step that
  shows it. The fix comes on request; *Apply it* edits the code, Ctrl+Z undoes it, and the next run
  says what it saved.
- Code: `include/heapray/advice.hpp`, `src/advice/`, `tools/studio/helper.cpp`. clang-tidy (package
  clang-tools-extra) is run on the side. It misses `v[i]` on a parameter, so `find_read_only_copies`
  reads the source too, and the run must show that nothing wrote to the copy.
- `advice_tests` has a flawed and a fixed program for each flaw: the fixed one must give nothing.

Known limits: local copies are only found by clang-tidy; a vector that grows on a line that also
allocates other things is not noticed; with `-O2` less is noticed, as copies are compiled away.

Found on the way: DynamoRIO's CMake script emptied the compiler flags of the whole folder, so
Release builds had no `-O3`. CMakeLists.txt now puts them back.

### M12: the editor (done)
- **Explorer** on the left, from a root folder (*File > Open folder*, remembered): folders open and
  close; add, rename, delete (to the desktop's trash). Run compiles the folder of the file in
  front, and the explorer says which; a yellow square marks each file it compiles. In a folder where
  several files have a `main`, each is a program by itself. Tabs may come from several folders.
- **While typing**, from clangd: the names that fit here, with their parameters and type (Ctrl+Space
  asks for them), header names, the parameters of a call, errors underlined once the typing pauses,
  what a name is under the mouse, F12 to its definition and Alt+Left back. Library files open read
  only. Without clangd, the words of the open files are suggested.
- **Folding** of every `{ }` block: the arrow beside the line number, Ctrl+Shift+[ and ], or the right
  click. A block opens by itself when a message or a step points inside.
- Code: `src/studio/language.cpp` (the protocol; never waits, starts clangd again once),
  `src/studio/json.cpp`, `tools/studio/explorer.cpp`, `tools/studio/assist.cpp`. clangd is told the flags of
  Build settings and the unsaved text of every tab.
- `language_tests` uses a server with bad manners (`tests/fixtures/fake_clangd.cpp`: late, split, broken,
  dying answers), then the real clangd.

Known limits: a loop without braces cannot be folded; code that only GCC accepts may be
underlined; while clangd reads the headers for the first time (a second or two), members are not
known yet. One line of the editor library was corrected (see its VERSION.txt).

### M13: settings (done)
- *File > Settings* (Ctrl+,), applied at once and kept in `studio.conf`; `heapray-view` reads the same
  file when it starts. *Usual look*, *Usual editor* and *Usual keys* go back to the defaults.
- **Look**: Dark, Light, High contrast; your own accent, background, text and code colours, kept for each
  theme, with a warning when something becomes hard to read; a colour-blind set for the memory levels;
  text from 80 to 200% (Ctrl+= and Ctrl+-), never larger than the window has room for.
- **Editor**: suggestions while typing, closing brackets, folding, tab width, spacing of the lines.
- **Keys**: click one, press the new one. A key that is taken, also by the editor, is refused with the
  name of what it does. Buttons, menus and messages show the key in use.
- Code: `src/view/preferences.cpp` (no GUI: the choices, the themes, their contrast, the file),
  `tools/viewer/keys.cpp` (every key, in one table), `tools/viewer/style.hpp` (the names of the colours, all
  from `the_theme`), `tools/studio/settings.cpp` (the window). New colours go in `Theme`, with a value
  for each theme. `kAccent` only fills, with `kOnAccent` on it; `kAccentInk` is for text and lines.
- `design_shots OUT look.theme=light look.text-size=150` retakes the pictures in any look.

Known limits: Esc and Enter cannot be changed; the editor's own keys (copy, undo...) neither; a running
`heapray-view` does not notice a change.

### M14: names from std, marked (done)
With `using namespace std;`, a yellow wavy line goes under each name that comes from std: `cout`,
`vector`, `string`, `endl`, `max`... Hovering it says that its full name is `std::cout`, and why
leaving out `std::` can clash with your own names. The right click offers *Write std::cout*, or
*Write std:: everywhere in this file, without using namespace std*: one Ctrl+Z undoes it all.

- How: the file is compiled twice with `clang++ -fsyntax-only`, as it is and with the directive
  blanked out. A name the second compile does not know, at a place where the first had no error,
  was found through the directive. clang's own suggestion is not used: next to a variable `count`,
  it suggests `count` for `cout`, not `std::cout`.
- Code: `include/heapray/std_names.hpp`, `src/studio/std_names.cpp` (no GUI), `Studio::mark_std_names`
  in `tools/studio/assist.cpp`. *Settings > Editor > Names from std* turns it off.
- `std_names_tests`: the directive in comments and strings, what clang says, a real run, and the
  fixed file compiles without the directive. `studio_ui_tests` applies both fixes and undoes them.

Known limits: names that are found anyway through their arguments (`sort(v.begin(), v.end())`)
are not marked, since they compile without the directive; a directive in a header is not seen.
One more line of the editor library was changed: a squiggle's tooltip no longer shows through a menu.

### M15: Growth, two charts and the run before (done)
The Growth tab is back to one chart for the steps and one for the extra memory, side by side,
under a verdict of three lines (the steps, what that shape usually means, the memory). The bars
of the doubling ratios are gone; the ratios are in the table.

- **The run before**: each measurement is kept. The next one shows it faded on both charts,
  labelled "before" (same function) or with its name (another function), and says in a line what
  changed at the biggest size both measured: "98% fewer steps (12M → 186K) and ×6.3 more memory at
  n = 400". *Keep it to compare* holds it while you try several changes; *Forget* drops it. While
  measuring, the new points land on top of it.
- In memory only: closing the studio forgets them.

### M16: installable, and a Flatpak (done, local)
- MIT licence (`LICENSE`), and what comes from others in `THIRD_PARTY.md`.
- `cmake --install` puts everything under one prefix, which can be anywhere: the programs find
  their client, DynamoRIO's few files and the fonts from where they are (`include/heapray/paths.hpp`).
  `HEAPRAY_BUNDLE_DYNAMORIO` keeps the 6 MB of DynamoRIO that the tracer needs.
- Desktop entry, icon and AppStream metainfo in `packaging/`, as `io.github.heapray.heapRay` (a
  placeholder id). The window says the same id, so the desktop shows its icon.
- `packaging/flatpak/`: a manifest on the Freedesktop SDK 26.08, with LLVM 23's clang, clangd and
  clang-tidy copied in. See `docs/PACKAGING.md`, which also lists what Flathub (and so Bazaar)
  will need: a public repository, a verified app id, DynamoRIO built from source, screenshots.

Found on the way: drrun starts a program by running `libdynamorio.so` itself, so it must stay executable.
Built and installed for the user on 2026-12-21. Inside the sandbox, g++, clang, clangd and clang-tidy are
found, a run is recorded and opens on the map, and Growth measures. DynamoRIO's files must not be
stripped (`strip: false`). flatpak-builder-lint's only error is the placeholder app id's missing repository.

### M17: panes the mouse resizes (done)
In every view, the gap between two panes can be dragged: the explorer, the editors and the panel
below them, the program's output, its input and the messages (Code); the source, the map, the
step's details and the variables (Map); the choices and the two charts (Growth). Where two borders
meet, the corner moves both. The border turns yellow under the mouse; a double-click gives back the
usual size, and *Settings > Look > Usual sizes* all of them.

- Sizes are fractions of the room the panes share, so they still fit another window or text size.
  Kept in `studio.conf` as `layout.map.source=0.25` (`Preferences::layout`); `heapray-view` reads them.
- Each pane keeps room for what it shows (about 6 to 22 em, depending on the pane).
- Code: `pane`, `border` and `corner` in `tools/viewer/widgets.cpp`. They take no room in the layout
  (ImGui's `ItemAdd` and `ButtonBehavior`), and a drag only counts once the mouse moves, so a
  double-click is not undone by the click held still.
- `studio_ui_tests` drags a border, a corner and past a limit, starts again, and double-clicks.

### M18: the start menu, the tour and the moving icon (done)
heapRay opens on a start menu: the icon comes alive, then the last program, the tour, a new program,
a folder, the recent programs and the examples. *Show this at start* (also in *Settings > Look*) turns
it off; opening a file directly skips it; *Help > Start menu* brings it back.

- **The tour** (*Help > Take the tour*): twelve steps on a small program, `tour/`. One part of the
  window stays lit, the rest is dimmed and cannot be clicked, and a card says what to do. Doing it is
  what moves on: Run, Next, a click on `x`, Measure... Steps can be skipped; Esc leaves, back to the
  program that was open. A changed `tour/` is never overwritten: the next tour takes `tour2/`.
- How: `viewer::mark("run")` where a part is drawn says where it is; `tools/studio/tour.cpp` puts four
  dark windows around it, so ImGui itself keeps the mouse out. A new step is a line in `tour_steps()`.
- **The icon in motion**: `tools/viewer/logo.cpp`, a function of the time only. `packaging/make-motion.sh`
  makes `design/motion/heapray-logo.{svg,mp4,gif}` from the same code.
- The version is CMake's (`project(... VERSION)`), and must match the newest release in the metainfo.
  `HEAPRAY_HOMEPAGE` is empty for now, so the menu shows no link: see `docs/PACKAGING.md`.
- `studio_ui_tests` walks the whole tour with the mouse and the keys, at three window sizes.

### Next
Nothing planned. Courses are parked (they would be M19 to M21). Flathub, once there is a public
repository.

### Later
- Live view: stream events while the program runs, instead of after it ends.
- Type into `std::cin` while the program runs.
- Programs built with CMake.
- Guided lessons.
- NUMA nodes as separate boxes.
- **GPU and Vulkan.** The same step-by-step idea on the other side of the PCIe bus: follow a Vulkan
  program's buffers and images (in host memory or in VRAM), what the transfers between CPU and GPU
  cost, and how the work spreads over the GPU's compute units.

## Known limits, and how heapRay shows them

- **The kernel is not traced.** A `write` system call is shown as a boundary event: the bytes
  leave the process and go to the kernel, then the terminal. Tracing the kernel side
  (perf, eBPF) may come later.
- **Speculation, out-of-order execution and hardware prefetchers** are modelled, not observed.
  The viewer marks such values `inferred`, like M1 does.
- **Threads.** Records are ordered within a thread. Across threads, the trace keeps the order in
  which each thread's buffer was written, which is approximate.
- **Child processes are not followed** (`fork`/`exec` from the traced program).
- **Linux x86-64 only** for now. DynamoRIO also supports Windows and AArch64, which leaves room
  for both.
