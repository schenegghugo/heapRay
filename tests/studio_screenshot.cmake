# Runs the first example in the studio without a window: the map after the run, then the
# code tab of a program that does not compile. Checks that the PNGs are there.
file(REMOVE_RECURSE ${OUT})
file(MAKE_DIRECTORY ${OUT})
execute_process(COMMAND ${STUDIO} --folder ${OUT} --run --size 1280x800 --screenshot ${OUT}/map.png
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(rc EQUAL 77)
  message("no Vulkan device: ${err}")
  cmake_language(EXIT 77)
endif()
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "heapray-studio failed (${rc}): ${err}")
endif()
if(NOT EXISTS ${OUT}/variables/variables.cpp)
  message(FATAL_ERROR "the program was not saved in --folder")
endif()
# A folder: two sources and a header.
file(WRITE ${OUT}/pair/main.cpp "#include \"twice.h\"\nint main() {\n    int x = twice(4);\n    return x - 8;\n}\n")
file(WRITE ${OUT}/pair/twice.cpp "#include \"twice.h\"\nint twice(int v) {\n    return 2 * v;\n}\n")
file(WRITE ${OUT}/pair/twice.h "#pragma once\nint twice(int v);\n")
execute_process(COMMAND ${STUDIO} --folder ${OUT} --run --tab code --size 1280x800 --screenshot ${OUT}/pair.png ${OUT}/pair
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "a program of several files failed (${rc}): ${err}")
endif()
# How a function grows.
file(WRITE ${OUT}/grow/main.cpp "#include <iostream>\nint work(int n) {\n    int s = 0;\n    for (int i = 0; i < n; ++i) s += i;\n    return s;\n}\nint main() {\n    int n = 0;\n    std::cin >> n;\n    std::cout << work(n) << std::endl;\n}\n")
execute_process(COMMAND ${STUDIO} --folder ${OUT} --measure work --target n --input "{n}" --size 1280x800 --screenshot ${OUT}/growth.png ${OUT}/grow
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0 OR NOT err MATCHES "Measured work at 8 sizes")
  message(FATAL_ERROR "measuring failed (${rc}): ${err}")
endif()
file(WRITE ${OUT}/bad.cpp "int main() {\n    int x = 5\n    return x;\n}\n")
execute_process(COMMAND ${STUDIO} --folder ${OUT} --run --size 1280x800 --screenshot ${OUT}/code.png ${OUT}/bad.cpp
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 1 OR NOT err MATCHES "did not compile")
  message(FATAL_ERROR "a program with an error: exit code ${rc}, ${err}")
endif()
foreach(png map pair growth code)
  file(SIZE ${OUT}/${png}.png size)
  if(size LESS 4000000)
    message(FATAL_ERROR "${png}.png is too small: ${size} bytes")
  endif()
endforeach()
