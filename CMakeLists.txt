cmake_minimum_required(VERSION 3.20)
project(heapRay VERSION 0.18.0 LANGUAGES C CXX)   # DynamoRIO's CMake config checks the C compiler

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The desktop's name for heapRay: window, desktop entry, icon and metainfo (packaging/).
set(HEAPRAY_APP_ID "io.github.heapray.heapRay" CACHE STRING "The application id")
# Where heapRay lives on the web, for the start menu's link. Empty: no link is shown.
set(HEAPRAY_HOMEPAGE "" CACHE STRING "The address of the public repository")

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "heapRay currently supports Linux only (Windows backend is planned).")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(hwprobe
  src/hwprobe/machine.cpp
  src/hwprobe/cpuid.cpp
  src/hwprobe/smbios.cpp
  src/hwprobe/linux_probe.cpp)
target_include_directories(hwprobe PUBLIC include PRIVATE src/hwprobe)

add_executable(heapray-probe tools/heapray_probe.cpp)
target_link_libraries(heapray-probe PRIVATE hwprobe)

# ---- M2: tracing --------------------------------------------------------------------------
# The .hrt reader/writer has no dependency; the tracer itself needs DynamoRIO, which the dev box
# (distrobox.ini) installs in /opt/dynamorio. Without it, everything else still builds.

add_library(hwtrace src/trace/trace_io.cpp)
target_include_directories(hwtrace PUBLIC include)

add_executable(heapray-trace-dump tools/heapray_trace_dump.cpp)
target_link_libraries(heapray-trace-dump PRIVATE hwtrace)

find_package(DynamoRIO QUIET PATHS /opt/dynamorio/cmake)
if(DynamoRIO_FOUND)
  message(STATUS "DynamoRIO ${DynamoRIO_VERSION} found: building the tracer")

  add_library(heapray_client SHARED src/trace/client.cpp)
  target_include_directories(heapray_client PRIVATE include)
  # This empties the compiler flags of the whole folder (-O3 of a Release build): put them back.
  set(kept CMAKE_C_FLAGS CMAKE_CXX_FLAGS)
  foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    list(APPEND kept CMAKE_C_FLAGS_${config} CMAKE_CXX_FLAGS_${config})
  endforeach()
  foreach(flags ${kept})
    set(kept_${flags} "${${flags}}")
  endforeach()
  configure_DynamoRIO_client(heapray_client)
  use_DynamoRIO_extension(heapray_client drmgr)
  use_DynamoRIO_extension(heapray_client drreg)
  use_DynamoRIO_extension(heapray_client drutil)
  use_DynamoRIO_extension(heapray_client drx)
  use_DynamoRIO_extension(heapray_client drsyms)   # finds the -from symbol
  use_DynamoRIO_extension(heapray_client drwrap)   # follows malloc and free
  foreach(flags ${kept})
    set(${flags} "${kept_${flags}}")
  endforeach()

  # drrun sits next to the cmake folder that find_package used.
  get_filename_component(HEAPRAY_DR_ROOT "${DynamoRIO_DIR}/.." ABSOLUTE)
  add_executable(heapray-trace tools/heapray_trace.cpp)
  target_include_directories(heapray-trace PRIVATE include)
  target_compile_definitions(heapray-trace PRIVATE
    HEAPRAY_DRRUN_PATH="${HEAPRAY_DR_ROOT}/bin64/drrun"
    HEAPRAY_CLIENT_PATH="$<TARGET_FILE:heapray_client>")
  add_dependencies(heapray-trace heapray_client)
else()
  message(STATUS "DynamoRIO not found (set DynamoRIO_DIR to its cmake folder): the tracer is skipped")
endif()

# ---- M3: symbolization -----------------------------------------------------------------------
# Reads DWARF with libdw and libelf (elfutils-devel, in the dev box). Without them, the rest
# still builds.

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBDW QUIET IMPORTED_TARGET libdw libelf)
endif()
if(LIBDW_FOUND)
  message(STATUS "libdw ${LIBDW_libdw_VERSION} found: building the symbolizer")
  add_library(hwsym src/symbols/symbols.cpp src/symbols/explain.cpp)
  target_include_directories(hwsym PUBLIC include)
  target_link_libraries(hwsym PUBLIC hwtrace PRIVATE PkgConfig::LIBDW)

  add_executable(heapray-explain tools/heapray_explain.cpp)
  target_link_libraries(heapray-explain PRIVATE hwsym)
else()
  message(STATUS "libdw not found (install elfutils-devel): the symbolizer is skipped")
endif()

# ---- M4: cache, TLB and page-walk simulator ------------------------------------------------

add_library(hwsim src/sim/cachesim.cpp src/sim/events_io.cpp)
target_include_directories(hwsim PUBLIC include PRIVATE src)
target_link_libraries(hwsim PUBLIC hwtrace hwprobe)

add_executable(heapray-sim tools/heapray_sim.cpp)
target_link_libraries(heapray-sim PRIVATE hwsim)

# ---- M5: microbenchmarks ----------------------------------------------------------------

add_library(hwbench src/hwbench/bench.cpp)
target_include_directories(hwbench PUBLIC include)
target_link_libraries(hwbench PUBLIC hwprobe)

add_executable(heapray-bench tools/heapray_bench.cpp)
target_link_libraries(heapray-bench PRIVATE hwbench)

# ---- measured complexity --------------------------------------------------------------------

find_package(Threads REQUIRED)
add_library(hwprocess src/process.cpp)
target_include_directories(hwprocess PUBLIC include)

add_library(hwcomplexity src/complexity/complexity.cpp)
target_include_directories(hwcomplexity PUBLIC include)
target_link_libraries(hwcomplexity PUBLIC hwtrace hwprocess Threads::Threads)

add_executable(heapray-complexity tools/heapray_complexity.cpp)
target_link_libraries(heapray-complexity PRIVATE hwcomplexity)
if(TARGET heapray-trace)
  target_compile_definitions(heapray-complexity PRIVATE HEAPRAY_TRACE_PATH="$<TARGET_FILE:heapray-trace>")
  add_dependencies(heapray-complexity heapray-trace)
endif()

# ---- M6: viewer ----------------------------------------------------------------------------

# The model behind the viewer: no GUI, tested on its own.
add_library(hwview src/view/replay.cpp src/view/layout.cpp src/view/preferences.cpp src/advice/reasons.cpp)
target_include_directories(hwview PUBLIC include)
target_link_libraries(hwview PUBLIC hwsim hwsym hwprocess)

# The viewer itself: Vulkan + GLFW + Dear ImGui (vendored in third_party/imgui).
find_package(Vulkan QUIET)
find_package(glfw3 QUIET)
if(Vulkan_FOUND AND glfw3_FOUND)
  message(STATUS "Vulkan and GLFW found: building heapray-view")
  set(IMGUI third_party/imgui)
  add_library(imgui STATIC
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/imgui_demo.cpp ${IMGUI}/backends/imgui_impl_glfw.cpp ${IMGUI}/backends/imgui_impl_vulkan.cpp)
  target_include_directories(imgui SYSTEM PUBLIC ${IMGUI} ${IMGUI}/backends)
  target_compile_options(imgui PRIVATE -w)   # third-party code: not our warnings
  target_link_libraries(imgui PUBLIC Vulkan::Vulkan glfw)

  add_library(viewer_ui STATIC tools/viewer/gfx.cpp tools/viewer/ui.cpp tools/viewer/map.cpp tools/viewer/widgets.cpp tools/viewer/keys.cpp tools/viewer/logo.cpp)   # shared with the studio
  target_compile_definitions(viewer_ui PRIVATE HEAPRAY_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts" HEAPRAY_APP_ID="${HEAPRAY_APP_ID}")
  target_include_directories(viewer_ui PUBLIC tools/viewer)
  target_link_libraries(viewer_ui PUBLIC hwview hwprobe imgui)

  add_executable(heapray-view tools/viewer/main.cpp)
  target_link_libraries(heapray-view PRIVATE viewer_ui)

  # The animated logo as files (design/motion): see tools/logo_film.cpp.
  add_executable(logo_film EXCLUDE_FROM_ALL tools/logo_film.cpp)
  target_link_libraries(logo_film PRIVATE viewer_ui)
else()
  message(STATUS "Vulkan or GLFW not found: heapray-view and heapray-studio are skipped (the dev box has them)")
endif()

# ---- M7: studio ----------------------------------------------------------------------------

# Compile, run, open: no GUI, tested on its own.
add_library(hwstudio src/studio/compiler.cpp src/studio/project.cpp src/studio/session.cpp src/studio/examples.cpp src/studio/source_scan.cpp
  src/studio/json.cpp src/studio/language.cpp   # the editor's completion (M12)
  src/studio/std_names.cpp   # names from std, marked (M14)
  src/advice/tidy.cpp src/advice/findings.cpp)   # the helper (M11)
target_include_directories(hwstudio PUBLIC include)
target_link_libraries(hwstudio PUBLIC hwview hwprocess hwcomplexity Threads::Threads)

# The window: an editor (ImGuiColorTextEdit, vendored), and the viewer's map.
if(TARGET viewer_ui AND TARGET heapray-trace)
  add_library(texteditor STATIC third_party/ImGuiColorTextEdit/TextEditor.cpp)
  target_include_directories(texteditor SYSTEM PUBLIC third_party/ImGuiColorTextEdit)
  target_compile_options(texteditor PRIVATE -w)
  target_link_libraries(texteditor PUBLIC imgui)

  # All of the window but main(): the studio, its tests and design_shots share it.
  add_library(studio_ui STATIC tools/studio/studio.cpp tools/studio/files.cpp tools/studio/growth.cpp tools/studio/helper.cpp
    tools/studio/explorer.cpp tools/studio/assist.cpp tools/studio/settings.cpp tools/studio/start.cpp tools/studio/tour.cpp)
  target_include_directories(studio_ui PUBLIC tools/studio)
  target_link_libraries(studio_ui PUBLIC hwstudio viewer_ui texteditor)
  target_compile_definitions(studio_ui PRIVATE HEAPRAY_VERSION="${PROJECT_VERSION}")

  add_executable(heapray-studio tools/studio/main.cpp)
  target_link_libraries(heapray-studio PRIVATE studio_ui)
  target_compile_definitions(heapray-studio PRIVATE HEAPRAY_TRACE_PATH="$<TARGET_FILE:heapray-trace>"
    HEAPRAY_VERSION="${PROJECT_VERSION}" HEAPRAY_HOMEPAGE="${HEAPRAY_HOMEPAGE}")
  add_dependencies(heapray-studio heapray-trace)

  # Pictures of every screen, for a design review: cmake --build build --target design_shots
  add_executable(design_shots EXCLUDE_FROM_ALL tools/design_shots.cpp)
  target_link_libraries(design_shots PRIVATE studio_ui)
  target_compile_definitions(design_shots PRIVATE HEAPRAY_TRACE_PATH="$<TARGET_FILE:heapray-trace>")
  add_dependencies(design_shots heapray-trace)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(hwprobe_tests tests/hwprobe_tests.cpp)
  target_link_libraries(hwprobe_tests PRIVATE hwprobe)
  target_include_directories(hwprobe_tests PRIVATE src/hwprobe)
  add_test(NAME hwprobe_tests COMMAND hwprobe_tests)
  target_compile_definitions(hwprobe_tests PRIVATE HEAPRAY_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

  add_executable(bench_tests tests/bench_tests.cpp)
  target_link_libraries(bench_tests PRIVATE hwbench)
  add_test(NAME bench_tests COMMAND bench_tests)

  add_executable(trace_tests tests/trace_tests.cpp)
  target_link_libraries(trace_tests PRIVATE hwtrace)
  if(TARGET heapray-trace)
    add_executable(trace_fixture_stores tests/fixtures/stores.cpp)
    target_compile_definitions(trace_tests PRIVATE
      HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>"
      HEAPRAY_FIXTURE="$<TARGET_FILE:trace_fixture_stores>")
    add_dependencies(trace_tests heapray-trace trace_fixture_stores)
  endif()
  add_test(NAME trace_tests COMMAND trace_tests)

  add_executable(sim_tests tests/sim_tests.cpp)
  target_link_libraries(sim_tests PRIVATE hwsim)
  if(TARGET heapray-trace)
    add_executable(trace_fixture_stream tests/fixtures/stream.cpp)
    target_compile_definitions(sim_tests PRIVATE
      HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>"
      HEAPRAY_STREAM_FIXTURE="$<TARGET_FILE:trace_fixture_stream>")
    add_dependencies(sim_tests heapray-trace trace_fixture_stream)
  endif()
  add_test(NAME sim_tests COMMAND sim_tests)

  add_executable(complexity_tests tests/complexity_tests.cpp)
  target_link_libraries(complexity_tests PRIVATE hwcomplexity)
  if(TARGET heapray-trace)
    add_executable(trace_fixture_growth tests/fixtures/growth.cpp)
    target_compile_options(trace_fixture_growth PRIVATE -g -O0)
    target_compile_definitions(complexity_tests PRIVATE
      HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>"
      HEAPRAY_GROWTH_FIXTURE="$<TARGET_FILE:trace_fixture_growth>")
    add_dependencies(complexity_tests heapray-trace trace_fixture_growth)
  endif()
  add_test(NAME complexity_tests COMMAND complexity_tests)

  add_executable(view_tests tests/view_tests.cpp)
  target_link_libraries(view_tests PRIVATE hwview)
  if(TARGET heapray-trace)
    target_compile_definitions(view_tests PRIVATE
      HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>"
      HEAPRAY_VARS_FIXTURE="$<TARGET_FILE:trace_fixture_vars>"
      HEAPRAY_VARS_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/vars.cpp")
    add_dependencies(view_tests heapray-trace trace_fixture_vars)
  endif()
  add_test(NAME view_tests COMMAND view_tests)
  # The viewer, without a window: renders the first screen of a trace to a PNG. Skipped (77)
  # where there is no Vulkan device at all.
  if(TARGET heapray-view AND TARGET heapray-trace)
    add_test(NAME view_screenshot COMMAND ${CMAKE_COMMAND}
      -DTRACE_TOOL=$<TARGET_FILE:heapray-trace> -DVIEW=$<TARGET_FILE:heapray-view>
      -DVIEW_TESTS=$<TARGET_FILE:view_tests> -DFIXTURE=$<TARGET_FILE:trace_fixture_vars> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/view_test
      -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/view_screenshot.cmake)
    set_tests_properties(view_screenshot PROPERTIES SKIP_RETURN_CODE 77)
  endif()

  add_executable(studio_tests tests/studio_tests.cpp)
  target_link_libraries(studio_tests PRIVATE hwstudio)
  if(TARGET heapray-trace)
    target_compile_definitions(studio_tests PRIVATE HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>")
    add_dependencies(studio_tests heapray-trace)
  endif()
  add_test(NAME studio_tests COMMAND studio_tests)

  add_executable(fake_clangd tests/fixtures/fake_clangd.cpp)
  target_link_libraries(fake_clangd PRIVATE hwstudio)
  add_executable(language_tests tests/language_tests.cpp)
  target_link_libraries(language_tests PRIVATE hwstudio)
  target_compile_definitions(language_tests PRIVATE FAKE_CLANGD="$<TARGET_FILE:fake_clangd>")
  add_dependencies(language_tests fake_clangd)
  add_test(NAME language_tests COMMAND language_tests)
  add_executable(std_names_tests tests/std_names_tests.cpp)
  target_link_libraries(std_names_tests PRIVATE hwstudio)
  target_compile_definitions(std_names_tests PRIVATE HEAPRAY_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  add_test(NAME std_names_tests COMMAND std_names_tests)
  if(TARGET heapray-studio)
    add_executable(studio_ui_tests tests/studio_ui_tests.cpp)
    target_link_libraries(studio_ui_tests PRIVATE studio_ui)
    target_compile_definitions(studio_ui_tests PRIVATE HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>")
    add_test(NAME studio_ui_tests COMMAND studio_ui_tests)
    add_test(NAME studio_screenshot COMMAND ${CMAKE_COMMAND}
      -DSTUDIO=$<TARGET_FILE:heapray-studio> -DOUT=${CMAKE_CURRENT_BINARY_DIR}/studio_test
      -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/studio_screenshot.cmake)
    set_tests_properties(studio_ui_tests studio_screenshot PROPERTIES SKIP_RETURN_CODE 77)
  endif()

  add_executable(advice_tests tests/advice_tests.cpp)
  target_link_libraries(advice_tests PRIVATE hwstudio)
  if(TARGET heapray-trace)
    target_compile_definitions(advice_tests PRIVATE HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>")
    add_dependencies(advice_tests heapray-trace)
  endif()
  add_test(NAME advice_tests COMMAND advice_tests)
  set_tests_properties(advice_tests PROPERTIES SKIP_RETURN_CODE 77)

  if(TARGET hwsym)
    add_executable(symbols_tests tests/symbols_tests.cpp)
    target_link_libraries(symbols_tests PRIVATE hwsym)
    if(TARGET heapray-trace)
      # Always -g -O0, whatever the build type: the test checks names, lines and frames.
      add_executable(trace_fixture_vars tests/fixtures/vars.cpp)
      target_compile_options(trace_fixture_vars PRIVATE -g -O0)
      add_executable(trace_fixture_inlined tests/fixtures/inlined.cpp)
      target_compile_options(trace_fixture_inlined PRIVATE -g -O2)
      target_compile_definitions(symbols_tests PRIVATE
        HEAPRAY_TRACE_TOOL="$<TARGET_FILE:heapray-trace>"
        HEAPRAY_VARS_FIXTURE="$<TARGET_FILE:trace_fixture_vars>"
        HEAPRAY_VARS_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/vars.cpp"
        HEAPRAY_INLINED_FIXTURE="$<TARGET_FILE:trace_fixture_inlined>"
        HEAPRAY_INLINED_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/inlined.cpp")
      add_dependencies(symbols_tests heapray-trace trace_fixture_vars trace_fixture_inlined)
    endif()
    add_test(NAME symbols_tests COMMAND symbols_tests)
  endif()
endif()

# ---- M16: installing ---------------------------------------------------------------------
# PREFIX/bin: the programs. PREFIX/lib/heapray: the tracer's client, and with
# HEAPRAY_BUNDLE_DYNAMORIO the few files of DynamoRIO it needs (drrun, its two libraries and six
# extensions: a few MB of its 1.6 GB). PREFIX/share: fonts, desktop entry, icon, metainfo.
# The programs find these from where they are (include/heapray/paths.hpp): PREFIX can be anywhere.
include(GNUInstallDirs)
option(HEAPRAY_BUNDLE_DYNAMORIO "Install the parts of DynamoRIO that heapray-trace needs" OFF)

foreach(program heapray-studio heapray-view heapray-trace heapray-complexity heapray-explain heapray-probe)
  if(TARGET ${program})
    install(TARGETS ${program} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
endforeach()
if(TARGET heapray_client)
  install(TARGETS heapray_client LIBRARY DESTINATION lib/heapray)
  if(HEAPRAY_BUNDLE_DYNAMORIO)
    set(dr ${HEAPRAY_DR_ROOT})
    set(to lib/heapray/dynamorio)
    install(PROGRAMS ${dr}/bin64/drrun DESTINATION ${to}/bin64)
    # PROGRAMS, as they are executable: drrun starts the program by running libdynamorio.so itself.
    install(PROGRAMS ${dr}/lib64/release/libdynamorio.so ${dr}/lib64/release/libdrpreload.so DESTINATION ${to}/lib64/release)
    foreach(ext drmgr drreg drutil drx drsyms drwrap)
      install(PROGRAMS ${dr}/ext/lib64/release/lib${ext}.so DESTINATION ${to}/ext/lib64/release)
    endforeach()
    install(FILES ${dr}/License.txt DESTINATION ${to})
  endif()
endif()
install(DIRECTORY assets/fonts/ DESTINATION ${CMAKE_INSTALL_DATADIR}/heapray/fonts)
install(FILES LICENSE THIRD_PARTY.md DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/heapray)
install(FILES packaging/${HEAPRAY_APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/${HEAPRAY_APP_ID}.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES packaging/${HEAPRAY_APP_ID}.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
