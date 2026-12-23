<img src="design/motion/heapray-logo.svg" width="160" alt="">

# heapRay

A step-by-step visual replay of a C++ program's memory activity on your own hardware:
CPU, caches, RAM and SSD, drilled down one layer at a time.

The goal: write a program as small as Hello World, run it, then walk a 2D map of your own
machine and follow a variable from a register through L1, L2, L3 and RAM, and out through a
system call. See [docs/ROADMAP.md](docs/ROADMAP.md) for the architecture and milestones.

What works today:

- **M7 to M9, the studio.** `heapray-studio` is the place to start: write a program (or pick an
  example), press Run, and the map opens on what it did. Compiler errors are shown on their line
  with a hint in plain words; a crash opens at the instruction that caused it; F8 follows the
  variable under the cursor. A folder is a program: all its `.cpp` files are compiled together.
  The Growth tab shows how the work of one function grows with n, against what you expected.
- **M18, the start menu and the tour.** heapRay opens on a menu: the last program, the examples, and
  a tour that lights up one part of the window at a time and lets you use it. Help brings both back.
- **M11, the helper.** On each slow step, the map says if that was normal or avoidable. After a run,
  a list names what is worth changing: a vector copied for nothing, a loop against memory order,
  `new` without `delete`... with its cost in that run, the step that shows it, and the fix on
  request. With clang-tidy (`clang-tools-extra`, in the dev box) it notices more.
- **M12, the editor.** A file explorer, completion from your real includes, the parameters of a call,
  errors underlined while you write, go to definition, and folding. It uses clangd
  (`clang-tools-extra`, in the dev box).
- **M14 to M16.** With `using namespace std;`, the names that come from std are marked, with a fix.
  The Growth tab shows the steps and the memory side by side, against the measurement before,
  and says what a change saved. heapRay installs anywhere, and builds as a Flatpak
  ([docs/PACKAGING.md](docs/PACKAGING.md)). MIT licence.
- **M17.** Every pane can be resized by dragging its border, or a corner where two borders meet.
- **M13, settings.** Dark, light or high contrast, your own colours, a colour-blind set for the memory
  levels, the text size, the editor's behaviour and the keys (*File > Settings*).
- **M1, hardware discovery.** `heapray-probe` builds a tree of the machine (packages, cores,
  threads, every cache with size / line / sets / ways / sharing, TLBs, RAM and DIMMs, storage)
  plus the links between them, and saves it to a versioned binary file (`.hrm`).
- **M3, names.** `heapray-explain` says what every load and store touched, in source terms:
  `x` in `main` at line 25, `g_points[2].y`, the 32-byte heap block allocated at line 28, the
  return address of `bump`. `--var x` follows one variable. Reads DWARF with libdw.
- **M6 and M10, the viewer.** `heapray-view run.hrt` opens a window: your source on the left, a map of
  your machine in the middle, what each step did on the right. Step line by line (or by
  instruction, memory access, slow access), watch each load travel from where it was found to the
  core, zoom into a cache to see its sets and ways, follow a variable through the caches. Closer
  still: the pages your program uses in RAM, the memory sticks, the TLBs, and each page walk.
- **Complexity.** `heapray-complexity` runs your program at several sizes n and measures how
  the steps (instructions, the same on every run) and the extra memory of one function grow,
  fits them to O(1), O(log n), O(n), O(n log n), O(n²), O(n³), and compares them with the
  complexity you expected: "grows like O(n²): doubling n multiplied the steps by 4.00; target
  O(n log n) expects about 2.2; O(n²) usually means a loop inside a loop over the data".
- **M5, timing.** `heapray-bench` measures your machine: L1 4 cycles, L2 13, L3 64, RAM 345 on
  the author's. `heapray-sim` then says where the waiting went: "RAM served 4.5% of the
  accesses but 63% of the waiting".
- **M4, caches.** `heapray-sim` replays a trace against the machine model: every fetch, load
  and store goes through set-associative L1/L2/L3 caches with your CPU's real geometry and
  policy (AMD's victim L3, Intel's inclusive L3), TLBs and page walks. It says where each
  access was served from and writes it to a `.hre` file. Prefetchers and out-of-order
  execution are not modelled.
- **M2, tracing.** `heapray-trace` runs a program under DynamoRIO and records
  every executed instruction and every load and store, plus loaded modules, system calls and
  memory regions, to a `.hrt` file. `--from main` and `--modules` keep a trace to the part you
  care about. Records are delta-encoded: about 2 bytes per instruction, load or store. `heapray-trace-dump` summarises one, including how many
  loads and stores went to the stack, the heap, the program's code and data, and so on.

Every hardware number is tagged with where it came from: `reported` (sysfs, procfs, SMBIOS),
`cpuid`, `inferred` (heuristic) or `measured` (microbenchmark, coming in M5).

## Build

Linux x86-64 only for now. C++20. The probe has no third-party dependencies; the tracer needs
DynamoRIO and is skipped when it is not found; the symbolizer needs libdw (`elfutils-devel`);
the viewer and the studio need Vulkan and GLFW (skipped without them; Dear ImGui and the studio's editor are in `third_party/`).

The supported environment is the pinned dev box in `distrobox.ini` (Fedora 45, cmake, Ninja,
GCC, Clang, gdb, DynamoRIO 11.92 in `/opt/dynamorio`):

```sh
distrobox assemble create --replace --file distrobox.ini
distrobox enter heapray-dev
```

Then, inside the box:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

Use `CXX=clang++` and another build folder (e.g. `build-clang`) to build with Clang. The
viewer and the command-line tools that only read files also run on the host. The studio and the tracer
need a C++ compiler and DynamoRIO: run them in the box, also from the host with
`distrobox enter heapray-dev -- ./build/heapray-studio`.

## Run

```sh
./build/heapray-probe                 # print the tree
sudo ./build/heapray-probe -o me.hrm  # root lets it read SMBIOS: DIMMs, DDR speed, channels
./build/heapray-probe --load me.hrm   # print a saved model

./build/heapray-trace -o hello.hrt -- ./hello   # record a run (needs the dev box's DynamoRIO)
./build/heapray-trace-dump hello.hrt            # instructions, loads, stores, modules, regions, syscalls
./build/heapray-trace-dump --refs 50 hello.hrt  # also list the first 50 records

./build/heapray-trace --from main -o hello.hrt -- ./hello                  # leave out start-up
./build/heapray-trace --from main --modules hello -o hello.hrt -- ./hello  # only your own code

# The studio: write, run, explore. Start it where your compiler is (here, the dev box).
./build/heapray-studio                             # opens the Variables and pointers example (in the box)
./build/heapray-studio --machine me.hrm my.cpp     # your file, with measured latencies
./build/heapray-studio my_program/                 # a folder: all its .cpp files together

# The viewer alone: trace your program, then step through it on the map.
g++ -g -O0 hello.cpp -o hello
./build/heapray-trace --from main -o hello.hrt -- ./hello
./build/heapray-view hello.hrt                     # add --machine me.hrm for measured latencies

g++ -g -O0 vars.cpp -o vars                        # -g: debug information, for names and lines
./build/heapray-trace --from main -o vars.hrt -- ./vars
./build/heapray-explain vars.hrt                   # every load and store of your code, named
./build/heapray-explain --var x vars.hrt           # follow one variable

./build/heapray-bench --machine me.hrm -o me.hrm            # measure cache and RAM latency
./build/heapray-sim --machine me.hrm -o vars.hre vars.hrt   # what the caches and TLBs did
./build/heapray-sim --l3 inclusive vars.hrt                 # try another L3 policy

# how my_sort's time and memory grow with n ({n} is replaced by each size), against a target
./build/heapray-complexity --function my_sort --target 'n log n' --memory 1 -- ./sort {n}
```
