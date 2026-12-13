# App tests (PARADOX_BUILD_TESTS=ON). Run with ctest or .\build.ps1 -Tests.
#   paradox_app_tests  menu model, number formatting/parsing, hotkey ini, hotkey capture, command
#                      line; no window (uses the engine tests' framework, paradox_testlib)
#   app_render_empty   Paradox.exe renders its empty state offscreen (WARP) to a PNG in the build
#                      tree; settings go to a scratch folder there
#   app_render_badfile the same with a cheat file that has errors (problems card), no game needed
set(PARADOX_APP_TEST_WORK "${CMAKE_CURRENT_BINARY_DIR}/work")

add_executable(paradox_app_tests test_app.cpp)
target_compile_definitions(paradox_app_tests PRIVATE ${PARADOX_DEFINES}
    PARADOX_REPO_ROOT="${CMAKE_SOURCE_DIR}" PARADOX_TEST_WORK="${PARADOX_APP_TEST_WORK}")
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
