# Engine tests (PARADOX_BUILD_TESTS=ON). Run with ctest or .\build.ps1 -Tests.
#   paradox_engine_tests  unit tests: json, cheat file loader/validator, expressions (shared
#                         engine/tests/data/expressions.json), sigs DSL, hotkeys, value types
#   paradox_engine_e2e    starts its own copy of tools/paradox-re/tests/target/target.exe, attaches
#                         the engine and runs every action type; it stops only that process.
#                         It also uses the engine's internal capture.h to leave a hook in the
#                         target the way a crashed trainer would.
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

add_test(NAME engine_unit COMMAND paradox_engine_tests)
add_test(NAME engine_e2e COMMAND paradox_engine_e2e)
set_tests_properties(engine_e2e PROPERTIES TIMEOUT 600)
