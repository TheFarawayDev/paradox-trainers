# Paradox.exe: the game library and trainer window (milestones M3 and M4 of docs/platform/PLAN.md).
#   paradox_app_core  window-independent logic: menu model, settings (hotkey ini), command line,
#                     hotkey capture, the catalog, game detection (Steam VDF, Epic, GOG, manual)
#                     and the library model, running-game matching, play time, the hotkey tones,
#                     the in-game trainer launcher (plugin) and the helper (answers and the
#                     setup check); unit-tested by app/tests without a window
#   Paradox           Win32 + D3D11 + Dear ImGui exe (static CRT), with an offscreen render harness
#                     (--screenshot) used by app/tools/screenshots.ps1 and the app_render test
if(NOT TARGET paradox_imgui)
    message(FATAL_ERROR "app/ needs the paradox_imgui target (PARADOX_BUILD_APP or PARADOX_BUILD_IMGUI).")
endif()

set(PARADOX_APP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_library(paradox_app_core STATIC
    src/core/args.cpp src/core/args.h
    src/core/keys.cpp src/core/keys.h
    src/core/model.cpp src/core/model.h
    src/core/settings.cpp src/core/settings.h
    src/core/vdf.cpp src/core/vdf.h
    src/core/catalog.cpp src/core/catalog.h
    src/core/detect.cpp src/core/detect.h
    src/core/library.cpp src/core/library.h
    src/core/running.cpp src/core/running.h
    src/core/playtime.cpp src/core/playtime.h
    src/core/sounds.cpp src/core/sounds.h
    src/core/plugin.cpp src/core/plugin.h
    src/core/covers.cpp src/core/covers.h
    src/core/update.cpp src/core/update.h
    src/core/helper.cpp src/core/helper.h)
target_include_directories(paradox_app_core PUBLIC "${PARADOX_APP_DIR}")
target_compile_definitions(paradox_app_core PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_app_core PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_app_core PUBLIC paradox_engine shell32 ole32 advapi32 bcrypt)

add_executable(Paradox WIN32
    src/main.cpp
    src/trainer_window.cpp src/trainer_window.h
    src/library_window.cpp src/library_window.h
    src/splash.cpp src/splash.h
    src/kit/kit.h src/kit/theme.cpp src/kit/widgets.cpp src/kit/gfx.h src/kit/gfx.cpp src/kit/frame.h src/kit/frame.cpp
    src/Paradox.manifest
    res/paradox.rc)
set_target_properties(Paradox PROPERTIES OUTPUT_NAME "Paradox")
target_compile_definitions(Paradox PRIVATE ${PARADOX_DEFINES} PARADOX_APP_VERSION="${PROJECT_VERSION}")
target_compile_options(Paradox PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(Paradox PRIVATE paradox_app_core paradox_imgui
    d3d11 dxgi d3dcompiler dwmapi windowscodecs uuid ole32 shell32 user32 gdi32 winhttp winmm)

# The library reads <exe dir>\games\catalog.json and the cheat files it points to: copy the
# games/ tree (catalog, trainer.json, sigs.ini) next to Paradox.exe after every build.
add_custom_command(TARGET Paradox POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/games" "$<TARGET_FILE_DIR:Paradox>/games"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:Paradox>/licenses"
    COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_SOURCE_DIR}/supremeruler2030/third_party/imgui/LICENSE.txt" "$<TARGET_FILE_DIR:Paradox>/licenses/imgui.txt"
    COMMENT "Copying games/ (catalog and cheat files) and licenses/imgui.txt next to Paradox.exe"
    VERBATIM)
