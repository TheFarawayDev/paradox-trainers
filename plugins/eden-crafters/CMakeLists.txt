# The in-game helper of the Eden Crafters trainer: games/eden-crafters/paradox_eden_crafters.dll next
# to the app.
#   java/     the helper itself, built with a Java development kit (17 or newer), without the game
#   native/   the DLL the engine loads into the game; it carries the helper as a resource
#   test/     checks; see README.md
set(EDEN_JDKS "$ENV{JAVA_HOME_21_X64}" "$ENV{JAVA_HOME_17_X64}" "$ENV{JAVA_HOME}")
file(GLOB EDEN_INSTALLED LIST_DIRECTORIES true
    "$ENV{ProgramW6432}/Java/jdk*" "$ENV{ProgramW6432}/Eclipse Adoptium/jdk*" "$ENV{ProgramW6432}/Microsoft/jdk*")
set(EDEN_JDK "")
foreach(jdk IN LISTS EDEN_JDKS EDEN_INSTALLED)
    if(EDEN_JDK OR NOT jdk)
        continue()
    endif()
    file(TO_CMAKE_PATH "${jdk}" jdk)
    if(NOT EXISTS "${jdk}/bin/javac.exe" OR NOT EXISTS "${jdk}/include/jvmti.h")
        continue()
    endif()
    execute_process(COMMAND "${jdk}/bin/javac.exe" -version OUTPUT_VARIABLE version ERROR_VARIABLE version)
    if(version MATCHES "javac ([0-9]+)" AND CMAKE_MATCH_1 GREATER_EQUAL 17)
        set(EDEN_JDK "${jdk}")
    endif()
endforeach()
if(NOT EDEN_JDK)
    message(WARNING "No Java development kit (17 or newer) was found: the Eden Crafters trainer is built without its in-game helper and will not work.")
    return()
endif()

set(EDEN_JAR "${CMAKE_CURRENT_BINARY_DIR}/helper.jar")
set(EDEN_CLASSES "${CMAKE_CURRENT_BINARY_DIR}/classes")
file(GLOB EDEN_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/java/paradox/eden/*.java")
add_custom_command(
    OUTPUT "${EDEN_JAR}"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${EDEN_CLASSES}"
    COMMAND "${EDEN_JDK}/bin/javac.exe" --release 17 -encoding UTF-8 -Xlint:all -Werror -g:none -d "${EDEN_CLASSES}" ${EDEN_SOURCES}
    # Without compression and without a manifest: the loader reads it by itself.
    COMMAND "${EDEN_JDK}/bin/jar.exe" --create --no-compress --no-manifest --file "${EDEN_JAR}" -C "${EDEN_CLASSES}" .
    DEPENDS ${EDEN_SOURCES}
    COMMENT "Building the Eden Crafters helper"
    VERBATIM)

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/helper.rc.in" "HELPER 10 \"@EDEN_JAR@\"\n")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/helper.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/helper.rc" @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/helper.rc" PROPERTIES OBJECT_DEPENDS "${EDEN_JAR}")

add_library(paradox_eden_crafters SHARED native/loader.cpp "${CMAKE_CURRENT_BINARY_DIR}/helper.rc" "${EDEN_JAR}")
target_include_directories(paradox_eden_crafters SYSTEM PRIVATE "${EDEN_JDK}/include" "${EDEN_JDK}/include/win32")
target_compile_definitions(paradox_eden_crafters PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_eden_crafters PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${PARADOX_CXX_FLAGS} /WX>)
set_target_properties(paradox_eden_crafters PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PARADOX_BIN_DIR}/games/eden-crafters")

if(PARADOX_BUILD_TESTS)
    set(EDEN_CHECKS "${CMAKE_CURRENT_BINARY_DIR}/checks")
    file(GLOB_RECURSE EDEN_CHECK_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/test/*.java")
    add_custom_command(
        OUTPUT "${EDEN_CHECKS}/done"
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${EDEN_CHECKS}"
        COMMAND "${EDEN_JDK}/bin/javac.exe" --release 17 -encoding UTF-8 -Xlint:all -Werror -cp "${EDEN_JAR}" -d "${EDEN_CHECKS}" ${EDEN_CHECK_SOURCES}
        COMMAND ${CMAKE_COMMAND} -E touch "${EDEN_CHECKS}/done"
        DEPENDS ${EDEN_CHECK_SOURCES} "${EDEN_JAR}"
        COMMENT "Building the helper's checks"
        VERBATIM)
    add_custom_target(paradox_eden_crafters_checks ALL DEPENDS "${EDEN_CHECKS}/done")
    add_dependencies(paradox_eden_crafters_checks paradox_eden_crafters)
    # The cheat file and the helper name the same values.
    add_test(NAME eden_crafters_ids COMMAND "${EDEN_JDK}/bin/java.exe" -cp "${EDEN_JAR};${EDEN_CHECKS}"
        paradox.eden.CheckIds "${CMAKE_SOURCE_DIR}/games/eden-crafters/trainer.json")
    # The DLL in a Java program of our own: the helper starts, and its changes to running code work.
    add_test(NAME eden_crafters_start COMMAND "${EDEN_JDK}/bin/java.exe" -Xverify:all -cp "${EDEN_CHECKS}"
        paradox.eden.CheckStart "$<TARGET_FILE:paradox_eden_crafters>")
    set_tests_properties(eden_crafters_start PROPERTIES TIMEOUT 120)
endif()
