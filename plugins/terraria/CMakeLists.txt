# The in-game helper of the Terraria trainer, in games/terraria next to the app:
#   managed/  the helper itself (C#, .NET Framework 4.8, 32-bit), built with the .NET SDK against
#             stubs/, so without the game: paradox_terraria_managed.dll
#   native/   the 32-bit DLL the engine loads into the game, paradox_terraria.dll; it is built by the
#             32-bit tree (../../x86), and it starts the helper in the game's own .NET runtime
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
    message(WARNING "The .NET SDK was not found: the Terraria trainer is built without its in-game helper and will not work.")
    return()
endif()

set(MANAGED_OUT "${CMAKE_CURRENT_BINARY_DIR}/managed")
set(MANAGED_DLL "${MANAGED_OUT}/paradox_terraria_managed.dll")
file(GLOB MANAGED_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/managed/*.cs" "${CMAKE_CURRENT_SOURCE_DIR}/managed/*.csproj"
    "${CMAKE_CURRENT_SOURCE_DIR}/stubs/*/*.cs" "${CMAKE_CURRENT_SOURCE_DIR}/stubs/*/*.csproj")
add_custom_command(
    OUTPUT "${MANAGED_DLL}"
    COMMAND ${CMAKE_COMMAND} -E env --unset=LIB --unset=Platform DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
            "${PARADOX_DOTNET}" build "${CMAKE_CURRENT_SOURCE_DIR}/managed/paradox_terraria_managed.csproj"
            -c Release -v q --nologo -o "${MANAGED_OUT}" "-p:ParadoxObj=${CMAKE_CURRENT_BINARY_DIR}/obj/"
    COMMAND ${CMAKE_COMMAND} -E touch "${MANAGED_DLL}"
    DEPENDS ${MANAGED_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/Directory.Build.props"
    COMMENT "Building the Terraria helper"
    VERBATIM)
add_custom_target(paradox_terraria_managed ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PARADOX_BIN_DIR}/games/terraria"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MANAGED_DLL}" "${PARADOX_BIN_DIR}/games/terraria/"
    DEPENDS "${MANAGED_DLL}"
    VERBATIM)

# The cheat file and the helper name the same values.
if(PARADOX_BUILD_TESTS)
    set(STUBGEN_OUT "${CMAKE_CURRENT_BINARY_DIR}/stubgen")
    add_custom_command(
        OUTPUT "${STUBGEN_OUT}/stubgen.dll"
        COMMAND ${CMAKE_COMMAND} -E env --unset=LIB --unset=Platform DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
                "${PARADOX_DOTNET}" build "${CMAKE_CURRENT_SOURCE_DIR}/stubgen/stubgen.csproj"
                -c Release -v q --nologo -o "${STUBGEN_OUT}" "-p:ParadoxObj=${CMAKE_CURRENT_BINARY_DIR}/obj/"
        COMMAND ${CMAKE_COMMAND} -E touch "${STUBGEN_OUT}/stubgen.dll"
        DEPENDS stubgen/Program.cs stubgen/stubgen.csproj "${MANAGED_DLL}"
        COMMENT "Building the helper's checks"
        VERBATIM)
    add_custom_target(paradox_terraria_checks ALL DEPENDS "${STUBGEN_OUT}/stubgen.dll")
    add_dependencies(paradox_terraria_checks paradox_terraria_managed)
    add_test(NAME terraria_ids COMMAND "${PARADOX_DOTNET}" "${STUBGEN_OUT}/stubgen.dll" ids
        "${MANAGED_DLL}" "${MANAGED_OUT}" "${CMAKE_SOURCE_DIR}/games/terraria/trainer.json")
endif()
