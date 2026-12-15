# Installer tests (PARADOX_BUILD_TESTS=ON). Run with ctest or .\build.ps1 -Tests.
#   setup_unit            the payload format, and install, update and remove into a scratch folder
#                         in the build tree (shortcuts and registry values go to scratch places,
#                         never the real ones); then the real Paradox-Setup.exe and Uninstall.exe,
#                         run with /S /NOREGISTER into the same scratch tree
#   setup_render_welcome  Paradox-Setup.exe draws its first screen offscreen (WARP) to a PNG
#   setup_render_remove   the same for the uninstaller's question
set(PARADOX_SETUP_TEST_WORK "${CMAKE_CURRENT_BINARY_DIR}/work")

add_executable(paradox_setup_tests test_setup.cpp)
add_dependencies(paradox_setup_tests ParadoxSetup)
target_compile_definitions(paradox_setup_tests PRIVATE ${PARADOX_DEFINES} PARADOX_SETUP_EXE="$<TARGET_FILE:ParadoxSetup>")
target_include_directories(paradox_setup_tests PRIVATE "${CMAKE_SOURCE_DIR}/engine/tests")
target_compile_options(paradox_setup_tests PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_setup_tests PRIVATE paradox_setup_core paradox_testlib)

add_test(NAME setup_unit COMMAND paradox_setup_tests)
set_tests_properties(setup_unit PROPERTIES TIMEOUT 300)
add_test(NAME setup_render_welcome
    COMMAND ParadoxSetup --screenshot "${PARADOX_SETUP_TEST_WORK}/render/welcome.png" --state welcome)
add_test(NAME setup_render_updating
    COMMAND ParadoxSetup --screenshot "${PARADOX_SETUP_TEST_WORK}/render/updating.png" --state updating)
add_test(NAME setup_render_remove
    COMMAND ParadoxUninstall --screenshot "${PARADOX_SETUP_TEST_WORK}/render/remove.png" --state remove)
