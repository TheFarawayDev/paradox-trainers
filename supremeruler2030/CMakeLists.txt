# Paradox - Supreme Ruler 2030 trainer + multiplayer sync guard.
# Build:  .\build.ps1            (or: cmake -S . -B build -G "Visual Studio 17 2022" -A x64
#                                     cmake --build build --config Release)
cmake_minimum_required(VERSION 3.20)
project(Paradox VERSION 1.1.0 LANGUAGES C CXX)

if(NOT MSVC)
    message(FATAL_ERROR "Paradox builds with MSVC only (Visual Studio 2022 / Build Tools).")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Supreme Ruler 2030 is a 64-bit game: configure with -A x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static CRT: the DLL is loaded into the game and must not depend on a VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# User-facing files (DLL, launcher, sigs.ini, PDBs) go to bin/<config>; static libs to lib/<config>.
set(SC_BIN_DIR "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${SC_BIN_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${SC_BIN_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>")
set(CMAKE_PDB_OUTPUT_DIRECTORY "${SC_BIN_DIR}")

option(SC_BUILD_TESTS "Build the core/sync unit test executables in tools/tests" OFF)

set(SC_THIRD_PARTY "${CMAKE_SOURCE_DIR}/third_party")
set(SC_DEFINES WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
set(SC_CXX_FLAGS /W4 /permissive- /utf-8 /MP /EHsc)

# ------------------------------------------------------------------ third party: Dear ImGui
file(GLOB SC_IMGUI_SOURCES CONFIGURE_DEPENDS "${SC_THIRD_PARTY}/imgui/imgui*.cpp")
add_library(imgui STATIC
    ${SC_IMGUI_SOURCES}
    "${SC_THIRD_PARTY}/imgui/backends/imgui_impl_win32.cpp"
    "${SC_THIRD_PARTY}/imgui/backends/imgui_impl_dx11.cpp")
target_include_directories(imgui PUBLIC "${SC_THIRD_PARTY}/imgui" "${SC_THIRD_PARTY}/imgui/backends")
target_compile_definitions(imgui PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(imgui PRIVATE /W3 /utf-8 /MP)

# ------------------------------------------------------------------ third party: MinHook
add_library(minhook STATIC
    "${SC_THIRD_PARTY}/minhook/src/buffer.c"
    "${SC_THIRD_PARTY}/minhook/src/hook.c"
    "${SC_THIRD_PARTY}/minhook/src/trampoline.c"
    "${SC_THIRD_PARTY}/minhook/src/hde/hde64.c")
target_include_directories(minhook PUBLIC "${SC_THIRD_PARTY}/minhook/include")
target_compile_options(minhook PRIVATE /W3 /MP)

# data/sigs.ini -> bin/<config>, checked at build time (the file may be created after configuring).
# One target that the DLL and the launcher both depend on, so two parallel builds never copy at once.
set(SC_COPY_SCRIPT "${CMAKE_BINARY_DIR}/sc_copy_if_exists.cmake")
file(WRITE "${SC_COPY_SCRIPT}" [=[
if(EXISTS "${SRC}")
    file(MAKE_DIRECTORY "${DST_DIR}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${SRC}" "${DST_DIR}" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "Could not copy ${SRC} to ${DST_DIR}")
    endif()
endif()
]=])
add_custom_target(ParadoxData ALL
    COMMAND "${CMAKE_COMMAND}" "-DSRC=${CMAKE_SOURCE_DIR}/data/sigs.ini" "-DDST_DIR=${SC_BIN_DIR}" -P "${SC_COPY_SCRIPT}"
    COMMENT "Copying data/sigs.ini (if present) to bin/$<CONFIG>"
    SOURCES "${SC_COPY_SCRIPT}"
    VERBATIM)

# ------------------------------------------------------------------ Paradox.dll
file(GLOB_RECURSE SC_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.cpp")
file(GLOB_RECURSE SC_HEADERS CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/*.h")
if(SC_SOURCES)
    add_library(Paradox SHARED ${SC_SOURCES} ${SC_HEADERS})
    set_target_properties(Paradox PROPERTIES OUTPUT_NAME "Paradox" PREFIX "")
    target_include_directories(Paradox PRIVATE
        "${CMAKE_SOURCE_DIR}/src"
        "${SC_THIRD_PARTY}/imgui"
        "${SC_THIRD_PARTY}/imgui/backends"
        "${SC_THIRD_PARTY}/minhook/include")
    # SC_VERSION_STRING is what the sync handshake compares between players.
    target_compile_definitions(Paradox PRIVATE ${SC_DEFINES}
        SC_VERSION="${PROJECT_VERSION}" SC_VERSION_STRING="${PROJECT_VERSION}")
    target_compile_options(Paradox PRIVATE ${SC_CXX_FLAGS} "$<$<NOT:$<CONFIG:Debug>>:/Zi>")
    # Keep symbols for Release too: crash reports from the game are useless without them.
    target_link_options(Paradox PRIVATE "$<$<NOT:$<CONFIG:Debug>>:/DEBUG;/OPT:REF;/OPT:ICF>")
    target_link_libraries(Paradox PRIVATE d3d11 dxgi user32 imgui minhook)
    source_group(TREE "${CMAKE_SOURCE_DIR}/src" PREFIX "src" FILES ${SC_SOURCES} ${SC_HEADERS})
    add_dependencies(Paradox ParadoxData)
else()
    message(WARNING "No sources under src/ yet - the Paradox DLL target is skipped.")
endif()

# ------------------------------------------------------------------ ParadoxLauncher.exe
file(GLOB SC_LOADER_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/loader/*.cpp" "${CMAKE_SOURCE_DIR}/loader/*.rc")
add_executable(ParadoxLauncher ${SC_LOADER_SOURCES})
target_compile_definitions(ParadoxLauncher PRIVATE ${SC_DEFINES} UNICODE _UNICODE
    SC_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} SC_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    SC_VERSION_PATCH=${PROJECT_VERSION_PATCH} SC_VERSION="${PROJECT_VERSION}")
target_compile_options(ParadoxLauncher PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${SC_CXX_FLAGS}>")
target_link_libraries(ParadoxLauncher PRIVATE shell32 user32 ole32)
add_dependencies(ParadoxLauncher ParadoxData)
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT ParadoxLauncher)

# ------------------------------------------------------------------ tests (optional)
if(SC_BUILD_TESTS)
    enable_testing()
    file(GLOB SC_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/core/*.cpp")

    function(sc_add_test name)
        cmake_parse_arguments(T "" "" "SOURCES;DEFINES" ${ARGN})
        add_executable(${name} ${T_SOURCES})
        target_include_directories(${name} PRIVATE "${CMAKE_SOURCE_DIR}/src" "${SC_THIRD_PARTY}/imgui")
        target_compile_definitions(${name} PRIVATE ${SC_DEFINES} ${T_DEFINES})
        target_compile_options(${name} PRIVATE ${SC_CXX_FLAGS})
        target_link_libraries(${name} PRIVATE minhook user32)
        # Keep bin/<config> for the files users run.
        set_target_properties(${name} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>"
            PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/$<CONFIG>")
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    if(EXISTS "${CMAKE_SOURCE_DIR}/tools/tests/core_tests.cpp")
        sc_add_test(core_tests SOURCES "${CMAKE_SOURCE_DIR}/tools/tests/core_tests.cpp" ${SC_CORE_SOURCES})
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/tools/tests/sync_tests.cpp")
        # sync.cpp references the Steam wrapper (unused when the tests inject their own transport).
        # mods_state.cpp: the game-independent ModState part (permission + replication tests).
        set(SC_SYNC_TEST_SOURCES "${CMAKE_SOURCE_DIR}/tools/tests/sync_tests.cpp" "${CMAKE_SOURCE_DIR}/src/net/sync.cpp"
            "${CMAKE_SOURCE_DIR}/src/game/mods_state.cpp")
        if(EXISTS "${CMAKE_SOURCE_DIR}/src/net/steam.cpp")
            list(APPEND SC_SYNC_TEST_SOURCES "${CMAKE_SOURCE_DIR}/src/net/steam.cpp")
        endif()
        sc_add_test(sync_tests SOURCES ${SC_SYNC_TEST_SOURCES} ${SC_CORE_SOURCES} DEFINES SC_SYNC_TESTS)
    endif()
endif()
