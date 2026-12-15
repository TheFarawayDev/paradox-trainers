# App tests (PARADOX_BUILD_TESTS=ON). Run with ctest or .\build.ps1 -Tests.
#   paradox_app_tests  menu model, number formatting/parsing, hotkey ini, hotkey capture, command
#                      line; the library: VDF parser, Steam/Epic/GOG detection against the fixture
#                      tree data/library (never the real machine), catalog, badges and order, manual
#                      games; favourites, pinned cheats, play time and the hotkey tones (made-up
#                      clocks and statuses, nothing is played); the in-game trainer launcher (scripted, and for real against the
#                      test's own target process with paradox_test_plugin.dll); no window (uses
#                      the engine tests' framework, paradox_testlib)
#   app_render_library the library page from the fixture catalog and fixture Steam/Epic/GOG roots
#   app_render_legacy  the Supreme Ruler 2030 page (an in-game trainer) from the same fixtures
#   app_render_plugin  the same page while the trainer is loaded (--plugin-state, no process)
#   app_render_running the library with made-up running programs (--processes, never the real list)
#   app_render_help    the Help page answering a question, with the setup check
#   app_render_splash  one frame of the startup animation over the library
#   catalog_check      games/catalog.json is current (tools/catalog/build_catalog.py --check)
#   catalog_python     tools/catalog unit tests (Python, stdlib unittest)
#   app_render_empty   Paradox.exe renders its empty state offscreen (WARP) to a PNG in the build
#                      tree; settings go to a scratch folder there
#   app_render_badfile the same with a cheat file that has errors (problems card), no game needed
set(PARADOX_APP_TEST_WORK "${CMAKE_CURRENT_BINARY_DIR}/work")

# A do-nothing DLL for the in-game trainer launcher test, which loads it into its own test target.
add_library(paradox_test_plugin SHARED plugin_fixture.cpp)
target_compile_definitions(paradox_test_plugin PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_test_plugin PRIVATE ${PARADOX_CXX_FLAGS} /WX)

add_executable(paradox_app_tests test_app.cpp test_library.cpp test_helper.cpp test_plugin.cpp test_covers.cpp test_update.cpp test_playtime.cpp)
add_dependencies(paradox_app_tests paradox_test_plugin)
target_compile_definitions(paradox_app_tests PRIVATE ${PARADOX_DEFINES}
    PARADOX_REPO_ROOT="${CMAKE_SOURCE_DIR}" PARADOX_TEST_WORK="${PARADOX_APP_TEST_WORK}"
    PARADOX_TEST_PLUGIN="$<TARGET_FILE:paradox_test_plugin>")
target_include_directories(paradox_app_tests PRIVATE "${CMAKE_SOURCE_DIR}/engine/tests")
target_compile_options(paradox_app_tests PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_app_tests PRIVATE paradox_app_core paradox_testlib)

add_test(NAME app_unit COMMAND paradox_app_tests)
add_test(NAME app_render_empty
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/empty.png" --size 800x560 --frames 4 --delay 0
            --settings-dir "${PARADOX_APP_TEST_WORK}/render/settings")
add_test(NAME app_render_badfile
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/badfile.png" --size 800x560 --frames 4 --delay 0
            --settings-dir "${PARADOX_APP_TEST_WORK}/render/settings"
            "${CMAKE_CURRENT_SOURCE_DIR}/data/bad/trainer.json")
set_tests_properties(app_render_empty app_render_badfile PROPERTIES TIMEOUT 60)

# The library with fixture data only: --catalog and the detection roots point into data/library
# (the screenshot harness never reads the machine's real stores).
set(PARADOX_LIB_FIXTURE "${CMAKE_CURRENT_SOURCE_DIR}/data/library")
set(PARADOX_LIB_FIXTURE_ARGS
    --catalog "${PARADOX_LIB_FIXTURE}/games/catalog.json"
    --steam-root "${PARADOX_LIB_FIXTURE}/steam"
    --epic-file "${PARADOX_LIB_FIXTURE}/epic/LauncherInstalled.dat"
    --gog-file "${PARADOX_LIB_FIXTURE}/gog/gog_registry.json"
    --settings-dir "${PARADOX_APP_TEST_WORK}/render/library-settings")
add_test(NAME app_render_library
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/library.png" --size 800x560 --frames 4 --delay 0
            ${PARADOX_LIB_FIXTURE_ARGS})
add_test(NAME app_render_legacy
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/legacy.png" --size 800x560 --frames 4 --delay 0
            --page game:supremeruler2030 ${PARADOX_LIB_FIXTURE_ARGS})
add_test(NAME app_render_plugin
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/plugin.png" --size 800x560 --frames 4 --delay 0
            --page game:supremeruler2030 --processes "SupremeRuler2030.exe" --plugin-state loaded ${PARADOX_LIB_FIXTURE_ARGS})
add_test(NAME app_render_running
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/running.png" --size 800x560 --frames 4 --delay 0
            --processes "Moonwake.exe,QuietOrbit.exe" ${PARADOX_LIB_FIXTURE_ARGS})
add_test(NAME app_render_help
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/help.png" --size 800x560 --frames 4 --delay 0
            --page help --ask "how do I change a hotkey" ${PARADOX_LIB_FIXTURE_ARGS})
add_test(NAME app_render_splash
    COMMAND Paradox --screenshot "${PARADOX_APP_TEST_WORK}/render/splash.png" --size 800x560 --frames 4 --delay 0
            --splash 1.3 ${PARADOX_LIB_FIXTURE_ARGS})
set_tests_properties(app_render_library app_render_legacy app_render_plugin app_render_running app_render_help app_render_splash PROPERTIES TIMEOUT 60)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME catalog_check
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tools/catalog/build_catalog.py" --check)
    add_test(NAME catalog_python
        COMMAND "${Python3_EXECUTABLE}" -I -m unittest discover -s "${CMAKE_SOURCE_DIR}/tools/catalog" -p "test_*.py")
else()
    message(STATUS "Python 3 not found: the catalog tests (catalog_check, catalog_python) are skipped")
endif()
