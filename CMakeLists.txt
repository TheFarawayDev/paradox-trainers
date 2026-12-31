# Paradox platform: the trainer engine (engine/), and later the app (app/) and overlay.
# Build:  .\build.ps1            (or: cmake -S . -B build -G "Visual Studio 17 2022" -A x64
#                                     cmake --build build --config Release)
# Tests:  .\build.ps1 -Tests     (PARADOX_BUILD_TESTS=ON, then ctest)
#
# supremeruler2030/ is a separate CMake project with its own build.ps1 until milestone M5 moves it
# to games/supremeruler2030; this file does not build it.
cmake_minimum_required(VERSION 3.20)
# The version of the app and its installer. The release workflow builds with the same first two
# numbers and its run number as the third (.\build.ps1 -Version 0.1.7).
set(PARADOX_VERSION "0.1.0" CACHE STRING "Version of the Paradox app and installer")
project(ParadoxPlatform VERSION ${PARADOX_VERSION} LANGUAGES C CXX)

if(NOT MSVC)
    message(FATAL_ERROR "Paradox builds with MSVC only (Visual Studio 2022 / Build Tools).")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Paradox is 64-bit only: configure with -A x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT: the app must not depend on a VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(PARADOX_BIN_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PARADOX_BIN_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PARADOX_BIN_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>")
set(CMAKE_PDB_OUTPUT_DIRECTORY "${PARADOX_BIN_DIR}")

option(PARADOX_BUILD_TESTS "Build the engine tests (engine/tests)" OFF)
option(PARADOX_BUILD_IMGUI "Build the Dear ImGui library target (used by the app, milestone M3)" OFF)
option(PARADOX_BUILD_APP "Build the Paradox app (app/: Paradox.exe, the trainer window); needs Dear ImGui" ON)
if(PARADOX_BUILD_APP AND NOT EXISTS "${CMAKE_SOURCE_DIR}/app/CMakeLists.txt")
    set(PARADOX_BUILD_APP OFF)
endif()

set(PARADOX_DEFINES WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
set(PARADOX_CXX_FLAGS /W4 /permissive- /utf-8 /EHsc /MP)

# Dear ImGui is reused from supremeruler2030/third_party by path (not copied). Until M5 moves the
# game folder, this is the single copy in the repository.
set(PARADOX_IMGUI_DIR "${CMAKE_SOURCE_DIR}/supremeruler2030/third_party/imgui")
if(PARADOX_BUILD_IMGUI OR PARADOX_BUILD_APP)
    file(GLOB PARADOX_IMGUI_SOURCES CONFIGURE_DEPENDS "${PARADOX_IMGUI_DIR}/imgui*.cpp")
    add_library(paradox_imgui STATIC
        ${PARADOX_IMGUI_SOURCES}
        "${PARADOX_IMGUI_DIR}/backends/imgui_impl_win32.cpp"
        "${PARADOX_IMGUI_DIR}/backends/imgui_impl_dx11.cpp")
    target_include_directories(paradox_imgui PUBLIC "${PARADOX_IMGUI_DIR}" "${PARADOX_IMGUI_DIR}/backends")
    target_compile_definitions(paradox_imgui PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(paradox_imgui PRIVATE /W3 /utf-8 /MP)
endif()

if(PARADOX_BUILD_TESTS)
    enable_testing()
endif()
add_subdirectory(engine)

# The 32-bit parts (x86/): a build tree holds one kind of process, so they get a tree of their own,
# configured and built from here with the same generator. Their files land next to the 64-bit ones.
set(PARADOX_X86_DIR "${CMAKE_BINARY_DIR}/x86")
set(PARADOX_X86_ENV ${CMAKE_COMMAND} -E env --unset=Platform --unset=LIB --unset=LIBPATH --unset=INCLUDE --unset=VSCMD_ARG_TGT_ARCH)
set(PARADOX_X86_INSTANCE "")
if(CMAKE_GENERATOR_INSTANCE)
    set(PARADOX_X86_INSTANCE "-DCMAKE_GENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE}")
endif()
add_custom_target(paradox_x86 ALL
    COMMAND ${PARADOX_X86_ENV} "${CMAKE_COMMAND}" -S "${CMAKE_SOURCE_DIR}/x86" -B "${PARADOX_X86_DIR}" -G "${CMAKE_GENERATOR}" -A Win32
            ${PARADOX_X86_INSTANCE} "-DPARADOX_ROOT=${CMAKE_SOURCE_DIR}" "-DPARADOX_BIN=${CMAKE_BINARY_DIR}/bin"
            "-DPARADOX_BUILD_TESTS=${PARADOX_BUILD_TESTS}" --no-warn-unused-cli
    COMMAND ${PARADOX_X86_ENV} "${CMAKE_COMMAND}" --build "${PARADOX_X86_DIR}" --config $<CONFIG>
    COMMENT "Building the 32-bit parts"
    VERBATIM)

# The app (milestone M3): Paradox.exe, the trainer window.
if(PARADOX_BUILD_APP)
    add_subdirectory(app)
    # In-game helpers of cheat files (trainer.plugin); built first, because the app's build packs
    # everything next to it into the installer.
    add_subdirectory(plugins/rimworld)
    if(TARGET paradox_rimworld)
        add_dependencies(Paradox paradox_rimworld)
    endif()
    add_subdirectory(plugins/eden-crafters)
    if(TARGET paradox_eden_crafters)
        add_dependencies(Paradox paradox_eden_crafters)
    endif()
    add_subdirectory(plugins/volcanoids)
    if(TARGET paradox_volcanoids)
        add_dependencies(Paradox paradox_volcanoids)
    endif()
    add_subdirectory(plugins/worldbox)
    if(TARGET paradox_worldbox)
        add_dependencies(Paradox paradox_worldbox)
    endif()
    add_subdirectory(plugins/railroader)
    if(TARGET paradox_railroader)
        add_dependencies(Paradox paradox_railroader)
    endif()
    add_subdirectory(plugins/ages-of-conflict)
    if(TARGET paradox_ages_of_conflict)
        add_dependencies(Paradox paradox_ages_of_conflict)
    endif()
    add_subdirectory(plugins/first-strike)
    if(TARGET paradox_first_strike)
        add_dependencies(Paradox paradox_first_strike)
    endif()
    add_subdirectory(plugins/terraria)
    if(TARGET paradox_terraria_managed)
        add_dependencies(Paradox paradox_terraria_managed)
    endif()
    add_subdirectory(plugins/hacknet)
    if(TARGET paradox_hacknet_managed)
        add_dependencies(Paradox paradox_hacknet_managed)
    endif()
    add_dependencies(Paradox paradox_x86)
    # Paradox-Setup.exe and Uninstall.exe.
    add_subdirectory(installer)
endif()

if(PARADOX_BUILD_TESTS)
    add_subdirectory(engine/tests)
    if(PARADOX_BUILD_APP)
        add_subdirectory(app/tests)
        add_subdirectory(installer/tests)
    endif()
endif()
