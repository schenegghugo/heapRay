# What the interface uses today

Most of it is Dear ImGui's default dark theme. Only the colours of the map were chosen. All of it can change; the *meanings* below matter more than the values.

## Colours with a meaning

**Where an access was found.** On the map, the timeline and in the text.

| Meaning | Colour |
|---|---|
| L1, fastest | `#48be70` |
| L2 | `#b2cc40` |
| L3 | `#f2a230` |
| Another core's cache | `#b078f0` |
| RAM, slowest | `#e84848` |

**Other meanings**

| Meaning | Colour |
|---|---|
| The followed variable | `#50beff` |
| Searched, not found (outline) | `#c85050` |
| Page walk, numbers of an address | `#ffd25a` |
| Error text | `#ff736b` |
| Warning or caution text | `#ffd166` |
| Good news | `#73d98c` |
| Growth: measured | `#338ced` |
| Growth: target (dashed line) | `#e76624` |

Red currently means three things: RAM, a miss, and an error.

**Kinds of memory** (pages in RAM)

| Kind | Colour |
|---|---|
| Stack | `#687cc8` |
| Heap | `#68a868` |
| Code | `#b08064` |
| Other data | `#707c92` |

**Cache cells**: empty `#22262e`; in use, blue, brighter when more recent; changed and not written back, purple.

## Surfaces

| Surface | Colour |
|---|---|
| Panels | `#262626` |
| Editor | `#1e1e1e` |
| Text fields | `#1a1a1a` |
| Panel borders | `#4a4a53` |
| Buttons | `#31537b` |
| Run button | `#287846` |
| Stop button | `#963232` |
| Tab, active and inactive | `#3369ad`, `#2d5285` |
| Selected row | `#2f4968` |
| Map background | `#16181d` |
| Processor, core, active core | `#20242c`, `#2a303c`, `#323c52` |
| Cache, TLB | `#323a4a`, `#3a364a` |
| RAM, memory stick | `#2e3644`, `#264238` |
| Text on the map, main and secondary | `#e1e4eb`, `#8c929e` |

The neutral grey of the panels and the blue grey of the map come from two different places, and it shows.

## Type

- **Interface**: Adwaita Sans, 16 px, one size and one weight for everything. Noto Sans or DejaVu Sans when it is not installed.
- **Code**: Adwaita Mono, about 15 px.
- **On the map**: text grows with the zoom, from 8 to 22 px.

## Spacing and shape

- Dear ImGui's defaults: 8 px inside panels, 8 px between items across and 4 px down, 4 px by 3 px inside controls.
- Corners: 3 px on controls, up to 8 px on the map's boxes.
- Map tab: source 25% of the width, map 53%, description and variables 22%.

## Movement

- The dot travels from where the data was found to the core in 0.6 s, and faster while playing.
- Nothing else moves.

## Keys

F5 run, F7 compile, F8 follow the variable under the cursor, Ctrl+S, Ctrl+O. On the map: Left and Right step, Space plays, Home and End.
