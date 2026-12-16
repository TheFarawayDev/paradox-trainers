# The installer: Paradox-Setup.exe, which puts the app on a PC, and Uninstall.exe, which takes it
# off again. Written here, with nothing bundled from an installer toolkit.
#   paradox_setup_core  the payload format (pack) and what installing and removing do (install),
#                       and closing the copies of the app that run from the folder (running);
#                       no window; unit-tested by installer/tests
#   paradox_pack        build tool: packs the app's files into payload.bin
#   ParadoxUninstall    Uninstall.exe: the setup program without a payload
#   ParadoxSetup        Paradox-Setup.exe: the setup program with payload.bin as resource 100
# The window is drawn with the app's kit (app/src/kit), so it looks like the app.
if(NOT TARGET Paradox)
    message(FATAL_ERROR "installer/ needs the Paradox target (PARADOX_BUILD_APP).")
endif()

set(PARADOX_KIT_DIR "${CMAKE_SOURCE_DIR}/app/src")
set(PARADOX_SETUP_GEN "${CMAKE_CURRENT_BINARY_DIR}/gen")
configure_file(res/version.h.in "${PARADOX_SETUP_GEN}/setup_version.h" @ONLY)

add_library(paradox_setup_core STATIC src/pack.cpp src/pack.h src/install.cpp src/install.h
    src/running.cpp src/running.h)
target_include_directories(paradox_setup_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(paradox_setup_core PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_setup_core PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_setup_core PUBLIC cabinet shell32 ole32 advapi32 user32 uuid)

add_executable(paradox_pack src/pack_tool.cpp)
target_compile_definitions(paradox_pack PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_pack PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_pack PRIVATE paradox_setup_core)

set(PARADOX_SETUP_SOURCES
    src/main.cpp
    "${PARADOX_KIT_DIR}/kit/kit.h" "${PARADOX_KIT_DIR}/kit/theme.cpp" "${PARADOX_KIT_DIR}/kit/widgets.cpp"
    "${PARADOX_KIT_DIR}/kit/gfx.h" "${PARADOX_KIT_DIR}/kit/gfx.cpp"
    "${PARADOX_KIT_DIR}/kit/frame.h" "${PARADOX_KIT_DIR}/kit/frame.cpp"
    src/Setup.manifest)

function(paradox_setup_target name output rc)
    add_executable(${name} WIN32 ${PARADOX_SETUP_SOURCES} ${rc})
    set_target_properties(${name} PROPERTIES OUTPUT_NAME "${output}")
    target_include_directories(${name} PRIVATE "${PARADOX_KIT_DIR}" "${PARADOX_SETUP_GEN}" "${CMAKE_SOURCE_DIR}/app/res")
    target_compile_definitions(${name} PRIVATE ${PARADOX_DEFINES} PARADOX_APP_VERSION="${PROJECT_VERSION}")
    target_compile_options(${name} PRIVATE ${PARADOX_CXX_FLAGS} /WX)
    target_link_libraries(${name} PRIVATE paradox_setup_core paradox_imgui
        d3d11 dxgi dwmapi windowscodecs uuid ole32 shell32 user32 gdi32)
endfunction()

paradox_setup_target(ParadoxUninstall "Uninstall" res/uninstall.rc)

# The payload: what the installer puts on the PC. Packed on every build; paradox_pack leaves the
# file alone when nothing changed, so the installer is relinked only when its contents differ.
set(PARADOX_PAYLOAD_DIR "${CMAKE_BINARY_DIR}/setup-payload/$<CONFIG>")
add_custom_target(paradox_payload ALL
    COMMAND paradox_pack "${PARADOX_PAYLOAD_DIR}/payload.bin" "$<TARGET_FILE_DIR:Paradox>"
            Paradox.exe Uninstall.exe games licenses
    COMMENT "Packing the app's files for the installer"
    VERBATIM)
add_dependencies(paradox_payload Paradox ParadoxUninstall paradox_pack)

paradox_setup_target(ParadoxSetup "Paradox-Setup" res/setup.rc)
target_include_directories(ParadoxSetup PRIVATE "${PARADOX_PAYLOAD_DIR}")
add_dependencies(ParadoxSetup paradox_payload)
