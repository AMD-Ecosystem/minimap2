# minimap2 Alignment Library
# Contains: KSW2 alignment, CIGAR generation, alignment scoring
# Dependency chain: core -> seed -> chain -> align

# ============================================================================
# KSW2 SSE Objects - compiled separately with specific CPU flags
# These are created as OBJECT libraries for inclusion in the align library
# KSW2 objects link to mm2_core to get kalloc.h and other core headers
# ============================================================================

set(KSW2_INCLUDE_DIRS 
    ${CMAKE_SOURCE_DIR}/minimap2/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
)

if(SSE2_ONLY)
    # SSE2 only versions
    add_library(ksw2_extz2_sse OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_extz2_sse.c)
    target_compile_options(ksw2_extz2_sse PRIVATE -msse2)
    target_include_directories(ksw2_extz2_sse PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_extz2_sse PRIVATE mm2_core)
    
    add_library(ksw2_extd2_sse OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_extd2_sse.c)
    target_compile_options(ksw2_extd2_sse PRIVATE -msse2)
    target_include_directories(ksw2_extd2_sse PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_extd2_sse PRIVATE mm2_core)
    
    add_library(ksw2_exts2_sse OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_exts2_sse.c)
    target_compile_options(ksw2_exts2_sse PRIVATE -msse2)
    target_include_directories(ksw2_exts2_sse PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_exts2_sse PRIVATE mm2_core)
    
    # ksw2_ll_sse with SSE2
    add_library(ksw2_ll_sse OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_ll_sse.c)
    target_compile_options(ksw2_ll_sse PRIVATE -msse2)
    target_include_directories(ksw2_ll_sse PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_ll_sse PRIVATE mm2_core)
    
    set(KSW2_OBJECTS 
        $<TARGET_OBJECTS:ksw2_extz2_sse>
        $<TARGET_OBJECTS:ksw2_extd2_sse>
        $<TARGET_OBJECTS:ksw2_exts2_sse>
        $<TARGET_OBJECTS:ksw2_ll_sse>
    )
else()
    # CPU dispatch with SSE2 and SSE4.1 versions
    # SSE4.1 versions
    add_library(ksw2_extz2_sse41 OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_extz2_sse.c)
    target_compile_options(ksw2_extz2_sse41 PRIVATE -msse4.1)
    target_compile_definitions(ksw2_extz2_sse41 PRIVATE KSW_CPU_DISPATCH)
    target_include_directories(ksw2_extz2_sse41 PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_extz2_sse41 PRIVATE mm2_core)
    
    add_library(ksw2_extd2_sse41 OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_extd2_sse.c)
    target_compile_options(ksw2_extd2_sse41 PRIVATE -msse4.1)
    target_compile_definitions(ksw2_extd2_sse41 PRIVATE KSW_CPU_DISPATCH)
    target_include_directories(ksw2_extd2_sse41 PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_extd2_sse41 PRIVATE mm2_core)
    
    add_library(ksw2_exts2_sse41 OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_exts2_sse.c)
    target_compile_options(ksw2_exts2_sse41 PRIVATE -msse4.1)
    target_compile_definitions(ksw2_exts2_sse41 PRIVATE KSW_CPU_DISPATCH)
    target_include_directories(ksw2_exts2_sse41 PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_exts2_sse41 PRIVATE mm2_core)
    
    # SSE2 versions
    add_library(ksw2_extz2_sse2 OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_extz2_sse.c)
    target_compile_options(ksw2_extz2_sse2 PRIVATE -msse2 -mno-sse4.1)
    target_compile_definitions(ksw2_extz2_sse2 PRIVATE KSW_CPU_DISPATCH KSW_SSE2_ONLY)
    target_include_directories(ksw2_extz2_sse2 PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_extz2_sse2 PRIVATE mm2_core)
    
    add_library(ksw2_extd2_sse2 OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_extd2_sse.c)
    target_compile_options(ksw2_extd2_sse2 PRIVATE -msse2 -mno-sse4.1)
    target_compile_definitions(ksw2_extd2_sse2 PRIVATE KSW_CPU_DISPATCH KSW_SSE2_ONLY)
    target_include_directories(ksw2_extd2_sse2 PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_extd2_sse2 PRIVATE mm2_core)
    
    add_library(ksw2_exts2_sse2 OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_exts2_sse.c)
    target_compile_options(ksw2_exts2_sse2 PRIVATE -msse2 -mno-sse4.1)
    target_compile_definitions(ksw2_exts2_sse2 PRIVATE KSW_CPU_DISPATCH KSW_SSE2_ONLY)
    target_include_directories(ksw2_exts2_sse2 PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_exts2_sse2 PRIVATE mm2_core)
    
    # Dispatch object
    add_library(ksw2_dispatch OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_dispatch.c)
    target_compile_options(ksw2_dispatch PRIVATE -msse4.1)
    target_compile_definitions(ksw2_dispatch PRIVATE KSW_CPU_DISPATCH)
    target_include_directories(ksw2_dispatch PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_dispatch PRIVATE mm2_core)
    
    # ksw2_ll_sse with SSE2
    add_library(ksw2_ll_sse OBJECT ${CMAKE_CURRENT_SOURCE_DIR}/src/ksw2_ll_sse.c)
    target_compile_options(ksw2_ll_sse PRIVATE -msse2)
    target_include_directories(ksw2_ll_sse PRIVATE ${KSW2_INCLUDE_DIRS})
    target_link_libraries(ksw2_ll_sse PRIVATE mm2_core)
    
    set(KSW2_OBJECTS 
        $<TARGET_OBJECTS:ksw2_extz2_sse41>
        $<TARGET_OBJECTS:ksw2_extd2_sse41>
        $<TARGET_OBJECTS:ksw2_exts2_sse41>
        $<TARGET_OBJECTS:ksw2_extz2_sse2>
        $<TARGET_OBJECTS:ksw2_extd2_sse2>
        $<TARGET_OBJECTS:ksw2_exts2_sse2>
        $<TARGET_OBJECTS:ksw2_dispatch>
        $<TARGET_OBJECTS:ksw2_ll_sse>
    )
endif()

# ============================================================================
# Alignment Library - includes align.c, esterr.c and KSW2 objects
# ============================================================================

set(MM2_ALIGN_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/align.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/esterr.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/hit.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/pe.c
)

add_library(mm2_align STATIC 
    ${MM2_ALIGN_SOURCES}
    ${KSW2_OBJECTS}
)

target_include_directories(mm2_align
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/include>
)

# Link to chain (inherits chain's, seed's and core's public includes and dependencies)
target_link_libraries(mm2_align
    PUBLIC
        mm2_chain
        ${GPU_LIBS}
)

set_target_properties(mm2_align PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)


# GPU alignment support (conditional)
if(GPU STREQUAL "AMD")
    # GPU source files for alignment (.cpp files for HIP kernels)
    file(GLOB MM2_ALIGN_GPU_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/*.cpp")
    
    # Compile GPU sources into object files
    set(ALIGN_GPU_OBJECTS "")
    foreach(GPU_SRC ${MM2_ALIGN_GPU_SOURCES})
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
                    -I${CMAKE_SOURCE_DIR}/minimap2/align/include/gpu
                    -I${CMAKE_SOURCE_DIR}/cJSON
                    ${GPU_SRC} -o ${GPU_OBJ}
            DEPENDS ${GPU_SRC}
            COMMENT "Compiling Align GPU source ${GPU_SRC}"
            VERBATIM
        )
        list(APPEND ALIGN_GPU_OBJECTS ${GPU_OBJ})
    endforeach()
    
    # Create a custom target for GPU objects
    add_custom_target(mm2_align_gpu_objects DEPENDS ${ALIGN_GPU_OBJECTS})
    
    # Add GPU objects to mm2_align and ensure they're built first
    add_dependencies(mm2_align mm2_align_gpu_objects)
    target_sources(mm2_align PRIVATE ${ALIGN_GPU_OBJECTS})
    # HAVE_GPU_ALIGNMENT means GPU code is compiled and available
    # Runtime flag MM_F_GPU_ALIGN controls whether to use it
    target_compile_definitions(mm2_align PUBLIC HAVE_GPU_ALIGNMENT)
endif()

