# The runtime and its tests. The tools and the generator are Python and need no build.
#   cmake -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ && cmake --build build && ctest --test-dir build
cmake_minimum_required(VERSION 3.22)
project(EAFC26toLinux CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(module_loader STATIC runtime/loader/module_loader.cpp)
target_include_directories(module_loader PUBLIC runtime/loader)
target_compile_options(module_loader PRIVATE -Wall -Wextra)

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)  # with the packages lz4, capstone and unicorn
foreach(test analysis recompiler)
  add_test(NAME unit_${test} COMMAND ${Python3_EXECUTABLE} -m unittest discover -s tests/${test} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endforeach()
add_test(NAME two_modules COMMAND ${Python3_EXECUTABLE} tests/recompiler/run_modules.py --build ${CMAKE_BINARY_DIR}/two_modules
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME end_to_end COMMAND ${Python3_EXECUTABLE} tests/recompiler/run_e2e.py --build ${CMAKE_BINARY_DIR}/end_to_end
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
# The check for real games, on the two test modules.
add_test(NAME game_check COMMAND ${Python3_EXECUTABLE} tests/game/run_game.py main=${CMAKE_BINARY_DIR}/two_modules/main.nso
         renderer=${CMAKE_BINARY_DIR}/two_modules/renderer.nro --out ${CMAKE_BINARY_DIR}/game_check WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
# Shader instructions, run by Vulkan.
add_test(NAME shaders COMMAND ${Python3_EXECUTABLE} tests/graphics/run_shaders.py --build ${CMAKE_BINARY_DIR}/shaders WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
# The runtime with a test program (it draws, too: with any Vulkan driver and the validation layer), then the same through the two commands that a real game goes through.
add_test(NAME runtime COMMAND ${Python3_EXECUTABLE} tests/runtime/run_runtime.py --build ${CMAKE_BINARY_DIR}/runtime_test WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set(stand_in main=${CMAKE_BINARY_DIR}/runtime_test/main.nso sdk=${CMAKE_BINARY_DIR}/runtime_test/sdk.nso
    plugin=${CMAKE_BINARY_DIR}/runtime_test/plugin.nso --out ${CMAKE_BINARY_DIR}/start_check)
add_test(NAME start_check_code COMMAND ${Python3_EXECUTABLE} tests/game/run_game.py ${stand_in} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME start_check COMMAND ${Python3_EXECUTABLE} tests/game/start_game.py ${stand_in}
         --romfs ${CMAKE_BINARY_DIR}/runtime_test/romfs --title=0x1234 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(runtime PROPERTIES FIXTURES_SETUP stand_in)
set_tests_properties(start_check_code PROPERTIES FIXTURES_REQUIRED stand_in FIXTURES_SETUP stand_in_code)
set_tests_properties(start_check PROPERTIES FIXTURES_REQUIRED "stand_in;stand_in_code"
                     PASS_REGULAR_EXPRESSION "the program ended itself")
set_tests_properties(start_check PROPERTIES FAIL_REGULAR_EXPRESSION "FAILED")
set_tests_properties(two_modules PROPERTIES FIXTURES_SETUP test_modules)
set_tests_properties(game_check PROPERTIES FIXTURES_REQUIRED test_modules PASS_REGULAR_EXPRESSION "[1-9][0-9]* runs equal, 0 functions differ")
