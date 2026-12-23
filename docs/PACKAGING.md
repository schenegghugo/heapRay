# Packaging heapRay

heapRay is under the MIT licence (`LICENSE`); what it includes from others is in `THIRD_PARTY.md`.

## Installing from the sources

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DHEAPRAY_BUNDLE_DYNAMORIO=ON
cmake --build build
cmake --install build --prefix ~/.local     # or /usr, or any folder
```

What goes where:

| Where | What |
|---|---|
| `PREFIX/bin` | heapray-studio, heapray-view, heapray-trace, heapray-complexity, heapray-explain, heapray-probe |
| `PREFIX/lib/heapray` | the tracer's DynamoRIO client; with `HEAPRAY_BUNDLE_DYNAMORIO`, the parts of DynamoRIO it needs (drrun, libdynamorio, six extensions: about 6 MB of its 1.6 GB) |
| `PREFIX/share/heapray/fonts` | IBM Plex Mono |
| `PREFIX/share/{applications,metainfo,icons}` | the desktop entry, AppStream metainfo and icon, as `io.github.heapray.heapRay` |

The programs find these files from where they are (`include/heapray/paths.hpp`), so the prefix can
be anywhere. In the build tree, they use the paths CMake knew at build time.

At run time heapRay needs `g++` (or `clang++`) in the PATH. `clangd` and `clang-tidy` are
optional: without them there is no completion, and the helper notices less.

## The Flatpak

`packaging/flatpak/io.github.heapray.heapRay.yml` builds everything the app needs into one Flatpak:

- **The runtime is `org.freedesktop.Sdk`**, not only the Platform. Learners compile their programs
  inside the sandbox, so g++, the C++ headers and the linker must be there when the app runs.
- **clang, clangd and clang-tidy** are copied from the `llvm23` SDK extension at build time,
  with the libraries they load and clang's own headers. An SDK extension is not there at run time.
- **GLFW 3.4** is built from its source.
- **DynamoRIO** is the same pinned weekly build as the dev box. It is unpacked whole to build
  the tracer against, and only the parts the tracer needs are kept.
- **Permissions**:
  - `wayland`, `fallback-x11`, `ipc` and `dri` (Vulkan), for the window.
  - `--filesystem=home`, because the studio edits your own code in folders of your choice, with
    its own Open dialog.

Build and install it for yourself (once: `flatpak install --user flathub org.flatpak.Builder`):

```sh
flatpak run org.flatpak.Builder --user --install --install-deps-from=flathub --force-clean \
    build-flatpak packaging/flatpak/io.github.heapray.heapRay.yml
flatpak run io.github.heapray.heapRay
```

It then shows up in the app grid. To check the files the way Flathub does:

```sh
flatpak run --command=flatpak-builder-lint org.flatpak.Builder manifest packaging/flatpak/io.github.heapray.heapRay.yml
flatpak run --command=flatpak-builder-lint org.flatpak.Builder repo repo     # after a build with --repo=repo
```

In the Flatpak:

- Settings are kept in `~/.var/app/io.github.heapray.heapRay/config/heapray/`.
- Files deleted in the explorer go to your usual trash.

## From here to Bazaar (Flathub)

Bazzite's Bazaar shows the apps of Flathub. Getting there takes these steps, none of them done yet:

0. **The link in the start menu.** Once the repository is public, give its address to CMake:
   `cmake -S . -B build -DHEAPRAY_HOMEPAGE=https://github.com/NAME/heapRay`, and add the same line to
   `config-opts` in the Flatpak manifest. Until then no link is shown.
1. **A public git repository** for heapRay, for example on GitHub. Flathub builds from public
   sources only: the `dir` source in the manifest becomes a `git` source with a tag and a commit.
2. **The app id.** `io.github.heapray.heapRay` is a placeholder. Flathub checks that you control
   it: `io.github.NAME.heapRay` for a GitHub account or organisation called NAME.
   - Rename it in `CMakeLists.txt` (`HEAPRAY_APP_ID`).
   - Rename the three files in `packaging/`, and the id inside each.
   - Rename the manifest.
3. **DynamoRIO from source.** Flathub prefers that to a prebuilt tarball. It builds with CMake.
   Its weekly build is pinned because the last stable release (11.3) does not load with recent
   glibc versions: use a stable release once a newer one exists.
4. **The metainfo**:
   - Add `<url type="homepage">` and `<url type="vcs-browser">`.
   - Add `<screenshots>` with images served from the repository (`design/screens/` has them).
   - Add a `<release>` for each version.
   - Set the `<developer>` name to yours.
5. **The licence's copyright line** (`LICENSE`) needs your name.
6. **The submission**: a pull request to `flathub/flathub` with the manifest, following
   https://docs.flathub.org/docs/for-app-authors/submission. Its reviewers will ask why
   `--filesystem=home` is needed (an editor for your own files).
   - A smaller permission is possible: use the file chooser portal in the Open dialog, and keep
     `--filesystem=xdg-documents` or no file access at all.
7. **libdecor**, for window borders drawn by the app on GNOME Wayland. KDE (Bazzite's default)
   draws them itself.
