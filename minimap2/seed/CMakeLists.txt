# minimap2 Seeding Library
# Contains: minimizer sketching, seed collection, sdust filtering, index building
# Dependency chain: core -> seed

set(MM2_SEED_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/seed.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/seed_map.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sketch.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sdust.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/index.c
)

# Build as STATIC library
add_library(mm2_seed STATIC ${MM2_SEED_SOURCES})

target_include_directories(mm2_seed
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/include>
)

# Link to core (inherits core's public includes and dependencies)
target_link_libraries(mm2_seed
    PUBLIC
        mm2_core
        mm_log
)

set_target_properties(mm2_seed PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)
