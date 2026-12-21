# The in-game helper of the Ages of Conflict trainer: games/ages-of-conflict/paradox_ages_of_conflict.dll next to the app.
#   managed/  the helper itself (C#), built with the .NET SDK against stubs/, so without the game
#   native/   the DLL the engine loads into the game; it carries the helper as a resource
#   stubs/    names and shapes of the game members the helper uses, written by stubgen/
# See README.md.
# The 64-bit .NET first: the 32-bit one on PATH often has no SDK.
find_program(PARADOX_DOTNET dotnet PATHS "$ENV{ProgramW6432}/dotnet" "$ENV{ProgramFiles}/dotnet" NO_DEFAULT_PATH)
find_program(PARADOX_DOTNET dotnet)
set(PARADOX_DOTNET_SDKS "")
if(PARADOX_DOTNET)
    execute_process(COMMAND "${PARADOX_DOTNET}" --list-sdks OUTPUT_VARIABLE PARADOX_DOTNET_SDKS ERROR_QUIET)
endif()
if(NOT PARADOX_DOTNET_SDKS)
    message(WARNING "The .NET SDK was not found: the Ages of Conflict trainer is built without its in-game helper and will not work.")
    return()
endif()

set(MANAGED_OUT "${CMAKE_CURRENT_BINARY_DIR}/managed")
set(MANAGED_DLL "${MANAGED_OUT}/paradox_ages_of_conflict_managed.dll")
file(GLOB MANAGED_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/managed/*.cs" "${CMAKE_CURRENT_SOURCE_DIR}/managed/*.csproj"
    "${CMAKE_CURRENT_SOURCE_DIR}/stubs/*/*.cs" "${CMAKE_CURRENT_SOURCE_DIR}/stubs/*/*.csproj")
add_custom_command(
    OUTPUT "${MANAGED_DLL}"
    COMMAND ${CMAKE_COMMAND} -E env --unset=LIB DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
            "${PARADOX_DOTNET}" build "${CMAKE_CURRENT_SOURCE_DIR}/managed/paradox_ages_of_conflict_managed.csproj"
            -c Release -v q --nologo -o "${MANAGED_OUT}" "-p:ParadoxObj=${CMAKE_CURRENT_BINARY_DIR}/obj/"
    COMMAND ${CMAKE_COMMAND} -E touch "${MANAGED_DLL}"
    DEPENDS ${MANAGED_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/Directory.Build.props"
    COMMENT "Building the Ages of Conflict helper"
    VERBATIM)

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/helper.rc.in" "HELPER 10 \"@MANAGED_DLL@\"\n")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/helper.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/helper.rc" @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/helper.rc" PROPERTIES OBJECT_DEPENDS "${MANAGED_DLL}")

add_library(paradox_ages_of_conflict SHARED native/loader.cpp "${CMAKE_CURRENT_BINARY_DIR}/helper.rc" "${MANAGED_DLL}")
target_compile_definitions(paradox_ages_of_conflict PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_ages_of_conflict PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${PARADOX_CXX_FLAGS} /WX>)
set_target_properties(paradox_ages_of_conflict PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PARADOX_BIN_DIR}/games/ages-of-conflict")

# The cheat file and the helper name the same values.
if(PARADOX_BUILD_TESTS)
    set(STUBGEN_OUT "${CMAKE_CURRENT_BINARY_DIR}/stubgen")
    add_custom_command(
        OUTPUT "${STUBGEN_OUT}/stubgen.dll"
        COMMAND ${CMAKE_COMMAND} -E env --unset=LIB DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
                "${PARADOX_DOTNET}" build "${CMAKE_CURRENT_SOURCE_DIR}/stubgen/stubgen.csproj"
                -c Release -v q --nologo -o "${STUBGEN_OUT}" "-p:ParadoxObj=${CMAKE_CURRENT_BINARY_DIR}/obj/"
        COMMAND ${CMAKE_COMMAND} -E touch "${STUBGEN_OUT}/stubgen.dll"
        DEPENDS stubgen/Program.cs stubgen/stubgen.csproj "${MANAGED_DLL}"
        COMMENT "Building the helper's checks"
        VERBATIM)
    add_custom_target(paradox_ages_of_conflict_checks ALL DEPENDS "${STUBGEN_OUT}/stubgen.dll")
    add_dependencies(paradox_ages_of_conflict_checks paradox_ages_of_conflict)
    add_test(NAME ages_of_conflict_ids COMMAND "${PARADOX_DOTNET}" "${STUBGEN_OUT}/stubgen.dll" ids
        "${MANAGED_DLL}" "${MANAGED_OUT}" "${CMAKE_SOURCE_DIR}/games/ages-of-conflict/trainer.json")
endif()
