# Engine tests (PARADOX_BUILD_TESTS=ON). Run with ctest or .\build.ps1 -Tests.
#   paradox_engine_tests  unit tests: json, cheat file loader/validator, expressions (shared
#                         engine/tests/data/expressions.json), sigs DSL, hotkeys, value types
#   paradox_engine_e2e    starts its own copy of tools/paradox-re/tests/target/target.exe, attaches
#                         the engine and runs every action type; it stops only that process.
#                         It also uses the engine's internal capture.h to leave a hook in the
#                         target the way a crashed trainer would.
#   paradox_engine_helper loads a stand-in in-game helper (helper/fixture.cpp) into a process of its
#                         own (helper/host.cpp) and uses it through a cheat file; the captures and
#                         code caves of a 32-bit game (helper/game32.cpp) are tested there too
set(PARADOX_TEST_DEFINES
    ${PARADOX_DEFINES}
    PARADOX_REPO_ROOT="${CMAKE_SOURCE_DIR}"
    PARADOX_TEST_WORK="${CMAKE_CURRENT_BINARY_DIR}/work")

add_library(paradox_testlib STATIC test_framework.cpp test_framework.h)
target_compile_definitions(paradox_testlib PRIVATE ${PARADOX_TEST_DEFINES})
target_compile_options(paradox_testlib PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_testlib PUBLIC paradox_engine)

add_executable(paradox_engine_tests
    test_json.cpp test_types.cpp test_expr.cpp test_sigs.cpp test_cheatfile.cpp test_hotkeys.cpp)
target_compile_definitions(paradox_engine_tests PRIVATE ${PARADOX_TEST_DEFINES})
target_compile_options(paradox_engine_tests PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_engine_tests PRIVATE paradox_testlib)
target_include_directories(paradox_engine_tests PRIVATE "${CMAKE_SOURCE_DIR}/engine/src")   # capture.h: the cave code

add_executable(paradox_engine_e2e test_e2e.cpp)
target_compile_definitions(paradox_engine_e2e PRIVATE ${PARADOX_TEST_DEFINES})
target_compile_options(paradox_engine_e2e PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_engine_e2e PRIVATE paradox_testlib)
target_include_directories(paradox_engine_e2e PRIVATE "${CMAKE_SOURCE_DIR}/engine/src")

add_library(paradox_helper_fixture SHARED helper/fixture.cpp)
add_executable(paradox_helper_host helper/host.cpp)
add_executable(paradox_engine_helper test_helper.cpp)
foreach(t paradox_helper_fixture paradox_helper_host paradox_engine_helper)
    target_compile_definitions(${t} PRIVATE ${PARADOX_TEST_DEFINES})
    target_compile_options(${t} PRIVATE ${PARADOX_CXX_FLAGS} /WX)
endforeach()
# The 32-bit stand-ins come from the 32-bit tree (../../x86).
target_compile_definitions(paradox_engine_helper PRIVATE
    PARADOX_HELPER_DLL="$<TARGET_FILE:paradox_helper_fixture>" PARADOX_HELPER_HOST="$<TARGET_FILE:paradox_helper_host>"
    PARADOX_HELPER_DLL32="${PARADOX_X86_DIR}/bin/$<CONFIG>/paradox_helper_fixture.dll"
    PARADOX_HELPER_HOST32="${PARADOX_X86_DIR}/bin/$<CONFIG>/paradox_helper_host.exe"
    PARADOX_GAME32="${PARADOX_X86_DIR}/bin/$<CONFIG>/paradox_game32.exe")
target_link_libraries(paradox_engine_helper PRIVATE paradox_testlib)
add_dependencies(paradox_engine_helper paradox_helper_fixture paradox_helper_host paradox_x86)

add_test(NAME engine_unit COMMAND paradox_engine_tests)
add_test(NAME engine_e2e COMMAND paradox_engine_e2e)
add_test(NAME engine_helper COMMAND paradox_engine_helper)
set_tests_properties(engine_helper PROPERTIES TIMEOUT 180)
set_tests_properties(engine_e2e PROPERTIES TIMEOUT 600)
