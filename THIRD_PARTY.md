# Code and fonts from others

heapRay itself is under the MIT licence (`LICENSE`). It includes or ships the following, each
under its own licence.

| What | Where | Licence |
|---|---|---|
| Dear ImGui 1.93.1 (Omar Cornut) | `third_party/imgui/` | MIT, `third_party/imgui/LICENSE.txt` |
| ImGuiColorTextEdit 1.93.1 (Johan A. Goossens' fork) | `third_party/ImGuiColorTextEdit/` | MIT, `third_party/ImGuiColorTextEdit/LICENSE` |
| IBM Plex Mono (IBM Corp.) | `assets/fonts/` | SIL Open Font License 1.1, `assets/fonts/OFL.txt` |
| DynamoRIO (Google, VMware and others) | not in the sources; an installed copy holds the parts that `heapray-trace` uses, in `lib/heapray/dynamorio/` | BSD, except the drwrap and drutil extensions: LGPL 2.1. Both in `lib/heapray/dynamorio/License.txt` |

The Flatpak also builds GLFW (zlib licence) and copies clang, clangd and clang-tidy from LLVM
(Apache 2.0 with LLVM exceptions). GCC, the C++ library and the rest come from the Freedesktop
SDK that the Flatpak runs on, under their own licences.

DynamoRIO's drwrap and drutil are LGPL 2.1: they stay separate shared libraries
(`libdrwrap.so`, `libdrutil.so`), which you may replace with your own build of the same version.
