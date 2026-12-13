# paradox_engine: the data-driven trainer engine (static library, MSVC x64).
# Public headers: engine/include/paradox/*.h (start with engine.h).
file(GLOB PARADOX_ENGINE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
file(GLOB PARADOX_ENGINE_PRIVATE_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h")
file(GLOB PARADOX_ENGINE_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/include/paradox/*.h")

add_library(paradox_engine STATIC
    ${PARADOX_ENGINE_SOURCES} ${PARADOX_ENGINE_PRIVATE_HEADERS} ${PARADOX_ENGINE_HEADERS})
target_include_directories(paradox_engine
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(paradox_engine PRIVATE ${PARADOX_DEFINES})
target_compile_options(paradox_engine PRIVATE ${PARADOX_CXX_FLAGS} /WX)
target_link_libraries(paradox_engine PUBLIC user32 psapi)
