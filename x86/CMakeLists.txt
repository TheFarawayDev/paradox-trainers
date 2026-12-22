# The 32-bit parts of Paradox. A build tree holds one kind of process, so the root build configures and
# builds this one on its own (see paradox_x86 in ../CMakeLists.txt) and the files land next to the
# 64-bit ones:
#   paradox_terraria   the in-game helper's loader of the Terraria trainer (../plugins/terraria/native)
#   paradox_hacknet    the same for the Hacknet trainer (../plugins/hacknet/native)
#   with tests on:     32-bit stand-in games and a helper for the engine's helper test (../engine/tests/helper)
cmake_minimum_required(VERSION 3.20)
project(ParadoxX86 LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "This tree is the 32-bit one: configure it with -A Win32.")
endif()
if(NOT PARADOX_ROOT OR NOT PARADOX_BIN)
    message(FATAL_ERROR "Built by the root build, which passes PARADOX_ROOT and PARADOX_BIN.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(X86_DEFINES WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
set(X86_FLAGS /W4 /permissive- /utf-8 /EHsc /WX)

add_library(paradox_terraria SHARED "${PARADOX_ROOT}/plugins/terraria/native/loader.cpp")
target_compile_definitions(paradox_terraria PRIVATE ${X86_DEFINES})
target_compile_options(paradox_terraria PRIVATE ${X86_FLAGS})
set_target_properties(paradox_terraria PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PARADOX_BIN}/$<CONFIG>/games/terraria"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pdb/$<CONFIG>")

add_library(paradox_hacknet SHARED "${PARADOX_ROOT}/plugins/hacknet/native/loader.cpp")
target_compile_definitions(paradox_hacknet PRIVATE ${X86_DEFINES})
target_compile_options(paradox_hacknet PRIVATE ${X86_FLAGS})
set_target_properties(paradox_hacknet PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PARADOX_BIN}/$<CONFIG>/games/hacknet"
    PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pdb/$<CONFIG>")

if(PARADOX_BUILD_TESTS)
    add_library(paradox_helper_fixture SHARED "${PARADOX_ROOT}/engine/tests/helper/fixture.cpp")
    add_executable(paradox_helper_host "${PARADOX_ROOT}/engine/tests/helper/host.cpp")
    add_executable(paradox_game32 "${PARADOX_ROOT}/engine/tests/helper/game32.cpp")
    foreach(t paradox_helper_fixture paradox_helper_host paradox_game32)
        target_compile_definitions(${t} PRIVATE ${X86_DEFINES})
        target_compile_options(${t} PRIVATE ${X86_FLAGS})
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
    endforeach()
endif()
