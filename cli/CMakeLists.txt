# CLI tools for staged minimap2 mapping
# Each executable performs one stage of the mapping pipeline
# Note: CLI tools need internal headers not exposed by libminimap2

# Use common internal include paths defined in top-level CMakeLists.txt
# CLI tools need internal headers not exposed by libminimap2

# Seed stage executable - uses mm2_seed library only (standalone seeding)
add_executable(mm2_seed_cli mm2_seed.cpp)
set_target_properties(mm2_seed_cli PROPERTIES OUTPUT_NAME mm2_seed)
target_link_libraries(mm2_seed_cli PRIVATE mm2_seed cjson)
target_include_directories(mm2_seed_cli PRIVATE ${MM2_INTERNAL_INCLUDES})

# Chain stage executable - uses mm2_chain library only (standalone chaining)
add_executable(mm2_chain_cli mm2_chain.cpp)
set_target_properties(mm2_chain_cli PROPERTIES OUTPUT_NAME mm2_chain)
target_link_libraries(mm2_chain_cli PRIVATE mm2_chain cjson)
target_include_directories(mm2_chain_cli PRIVATE ${MM2_INTERNAL_INCLUDES})

# Align stage executable
add_executable(mm2_align_cli mm2_align.cpp)
set_target_properties(mm2_align_cli PROPERTIES OUTPUT_NAME mm2_align)
target_link_libraries(mm2_align_cli PRIVATE minimap2)
target_include_directories(mm2_align_cli PRIVATE ${MM2_INTERNAL_INCLUDES})

# Install targets (optional)
install(TARGETS mm2_seed_cli mm2_chain_cli mm2_align_cli
    RUNTIME DESTINATION bin
)
