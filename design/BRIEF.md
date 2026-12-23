# heapRay: brief for a UI and UX review

heapRay is a desktop program for people learning C++. They write a small program, press Run, and then walk through what it did, one step at a time, on a 2D map of their own computer: cores, caches, RAM. It answers questions that are invisible in an editor. Where does `x` live? Why is the second loop slower? What happens when I follow a null pointer?

It works today, but its interface grew one feature at a time and has never been looked at as a whole. That is what this review is for.

## Who it is for

Beginners in C++: they know `int`, loops and functions, and have heard of pointers. They have probably not heard of a cache line, a TLB or a page walk, and meeting those gently is the point. Teachers are the second audience: they show it on a projector.

Teaching value comes before precision. A clear picture that is slightly simplified is better than an exact one that nobody reads.

## What people do with it

1. **Write and run.** Pick an example or write a program, press Run, understand the compiler's errors. (Code tab: screens 01 to 07)
2. **Explore the map.** Step through the run and see each access travel from where it was found to the core. Follow one variable. Zoom into a cache, a TLB or RAM. (Map tab: screens 08 to 18)
3. **Measure growth.** Choose a function and the growth you expect, such as O(n log n), and see whether it holds. (Growth tab: screens 19 to 23)

## What we would like from the review

1. **The first minute.** Does someone who opens it for the first time know what to do, and why they would want to? Screen 01 is all they get.
2. **Hierarchy.** What should the eye land on in each tab? On the Map tab, the source, the map, the step's description and the variable list all compete.
3. **Density of the map.** Eight cores are drawn and usually one is used. How should the map give room to what matters in this step, without hiding that the rest exists?
4. **Stepping.** It is the main action, and its controls are the smallest on the screen. What should they be?
5. **Depth.** Zooming shows the inside of things. How does a learner discover that, and find the way back?
6. **Wording.** Labels and explanations are meant to be plain. Where do they fail?

Proposals can go from small fixes to a different layout. Please say which is which.

## What must stay

- **Honesty about the model.** The caches, TLBs and physical addresses are simulated. Where the screen says "simulated", "for illustration" or "typical latencies", a redesign can move or restyle the words but not lose them.
- **One colour for each level, everywhere**: L1, L2, L3, RAM. The map, the timeline and the text share them (see TOKENS.md). The colours can change; the consistency cannot.
- **The learner's own code stays in view** while stepping.
- **Errors never rely on colour alone.**

## Constraints

- A Linux desktop window, used with mouse and keyboard. No touch, no web, no mobile. It opens at 1600x1000 and should still work at 1280x800 (five screens are included at that size).
- Dark only today. A light theme would help on a projector and is open for discussion.
- Built with Dear ImGui (C++, drawn by Vulkan).
  - **Cheap**: layout, sizes, colours, spacing, type sizes, our own drawing (lines, boxes, text, icons from a font), tooltips, keyboard shortcuts, simple movement.
  - **Expensive**: blur and soft shadows, rich text inside a paragraph, complex animation, anything that expects HTML or CSS.
- Small team: a few changes that matter beat a complete new design system.

## Coming next

**Courses**: exercises written by teachers. They need a list of exercises, the task, a Check button and its results beside the editor, and sometimes a question to answer on the map. Nothing is built yet, so a place for it in the layout is very welcome. Without a course open, heapRay should work as it does now.

## In this package

| File | Contents |
|---|---|
| `SCREENS.md` | Each picture: what it shows and what the learner is trying to do |
| `ISSUES.md` | Weak points we already see |
| `TOKENS.md` | Colours, type and spacing in use today |
| `screens/` | 23 pictures at 1600x1000, and 5 of them again at 1280x800 (`-small`) |
| `source/` | The interface's code, for reference. `studio/` is the window, the Code and Growth tabs; `viewer/` is the Map tab |

The computer in the pictures is made up: 8 cores, 32 GB of RAM.
