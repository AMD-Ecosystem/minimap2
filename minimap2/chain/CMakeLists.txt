# minimap2 Chaining Library
# Contains: anchor chaining (DP, RMQ), hit processing, GPU chaining
# Dependency chain: core -> seed -> chain
#
# Public API: mm2_chain.h with mm_chain_query() entry point

set(MM2_CHAIN_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/chain_query.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/lchain.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/hit.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/pe.c
)

# Build as STATIC library
add_library(mm2_chain STATIC ${MM2_CHAIN_SOURCES})

target_include_directories(mm2_chain
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/gpu>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/cJSON>
)

# Link to seed (inherits seed's and core's public includes and dependencies)
target_link_libraries(mm2_chain
    PUBLIC
        mm2_seed
)

set_target_properties(mm2_chain PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# GPU chaining support (conditional)
if(GPU STREQUAL "AMD")
    # GPU source files for chaining
    file(GLOB MM2_CHAIN_GPU_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/*.cu")
    
    # Add debug.c if debug mode is analyze or verbose
    if(DEBUG_MODE STREQUAL "analyze" OR DEBUG_MODE STREQUAL "verbose")
        list(APPEND MM2_CHAIN_GPU_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/debug.c")
        message(STATUS "Chain GPU debug support enabled (including debug.c)")
    endif()
    
    # Compile GPU sources into object files
    set(CHAIN_GPU_OBJECTS "")
    foreach(GPU_SRC ${MM2_CHAIN_GPU_SOURCES})
        get_filename_component(GPU_OBJ_NAME ${GPU_SRC} NAME_WE)
        set(GPU_OBJ ${CMAKE_CURRENT_BINARY_DIR}/${GPU_OBJ_NAME}.o)
        
        # Separate CMAKE_C_FLAGS into a list to avoid space issues
        separate_arguments(C_FLAGS_LIST UNIX_COMMAND "${CMAKE_C_FLAGS}")
        
        add_custom_command(
            OUTPUT ${GPU_OBJ}
            COMMAND ${GPU_COMPILER} -c ${GPU_FLAGS} ${C_FLAGS_LIST} -fPIC 
                    -DHAVE_KALLOC -DMM_ENABLE_HIP ${CONFIG_DEFS}
                    -I${CMAKE_SOURCE_DIR}/minimap2/include
                    -I${CMAKE_SOURCE_DIR}/minimap2/core/include
                    -I${CMAKE_SOURCE_DIR}/minimap2/src
                    -I${CMAKE_SOURCE_DIR}/minimap2/seed/include
                    -I${CMAKE_SOURCE_DIR}/minimap2/chain/include
                    -I${CMAKE_SOURCE_DIR}/minimap2/chain/include/gpu
                    -I${CMAKE_SOURCE_DIR}/minimap2/align/include
                    -I${CMAKE_SOURCE_DIR}/cJSON
                    ${GPU_SRC} -o ${GPU_OBJ}
            DEPENDS ${GPU_SRC}
            COMMENT "Compiling Chain GPU source ${GPU_SRC}"
            VERBATIM
        )
        list(APPEND CHAIN_GPU_OBJECTS ${GPU_OBJ})
    endforeach()
    
    # Create a custom target for GPU objects
    add_custom_target(mm2_chain_gpu_objects DEPENDS ${CHAIN_GPU_OBJECTS})
    
    # Add GPU objects to mm2_chain and ensure they're built first
    add_dependencies(mm2_chain mm2_chain_gpu_objects)
    target_sources(mm2_chain PRIVATE ${CHAIN_GPU_OBJECTS})
endif()
