# CLI tools for staged minimap2 mapping
# Each executable performs one stage of the mapping pipeline
# CLI tools now work without minimap2 lib - they use mm2_seed/mm2_chain/mm2_align

# Use common internal include paths defined in top-level CMakeLists.txt

# Seed stage executable - uses mm2_seed (which includes mm2_core)
add_executable(mm2_seed_cli mm2_seed.cpp)
set_target_properties(mm2_seed_cli PROPERTIES OUTPUT_NAME mm2_seed)
target_link_libraries(mm2_seed_cli PRIVATE mm2_seed cjson mm_log)
target_include_directories(mm2_seed_cli PRIVATE ${MM2_INTERNAL_INCLUDES})

# Chain stage executable - uses mm_map_chain from minimap2 lib
add_executable(mm2_chain_cli mm2_chain.cpp)
set_target_properties(mm2_chain_cli PROPERTIES OUTPUT_NAME mm2_chain)
target_link_libraries(mm2_chain_cli PRIVATE mm2_chain cjson mm_log)
target_include_directories(mm2_chain_cli PRIVATE ${MM2_INTERNAL_INCLUDES})

# Align stage executable - uses mm2_align (which includes mm2_chain -> mm2_seed -> mm2_core)
add_executable(mm2_align_cli mm2_align.cpp)
set_target_properties(mm2_align_cli PROPERTIES OUTPUT_NAME mm2_align)
target_link_libraries(mm2_align_cli PRIVATE mm2_align cjson mm_log)
target_include_directories(mm2_align_cli PRIVATE ${MM2_INTERNAL_INCLUDES})

# Install targets (optional)
install(TARGETS mm2_seed_cli mm2_chain_cli mm2_align_cli
    RUNTIME DESTINATION bin
)
