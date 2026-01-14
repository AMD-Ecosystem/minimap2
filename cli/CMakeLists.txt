# CLI tools for staged minimap2 mapping
# Each executable performs one stage of the mapping pipeline

# Seed stage executable
add_executable(mm2_seed
    mm2_seed.cpp
)

target_link_libraries(mm2_seed
    PRIVATE
    minimap2
)

target_include_directories(mm2_seed PRIVATE
    ${CMAKE_SOURCE_DIR}/minimap2/include/minimap2
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
    ${CMAKE_SOURCE_DIR}/cJSON
)

# Chain stage executable
add_executable(mm2_chain
    mm2_chain.cpp
)

target_link_libraries(mm2_chain
    PRIVATE
    minimap2
)

target_include_directories(mm2_chain PRIVATE
    ${CMAKE_SOURCE_DIR}/minimap2/include/minimap2
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
    ${CMAKE_SOURCE_DIR}/cJSON
)

# Align stage executable
add_executable(mm2_align
    mm2_align.cpp
)

target_link_libraries(mm2_align
    PRIVATE
    minimap2
)

target_include_directories(mm2_align PRIVATE
    ${CMAKE_SOURCE_DIR}/minimap2/include/minimap2
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
    ${CMAKE_SOURCE_DIR}/cJSON
)

# Install targets (optional)
install(TARGETS mm2_seed mm2_chain mm2_align
    RUNTIME DESTINATION bin
)
