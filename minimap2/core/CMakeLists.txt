# minimap2 Core Library
# Contains: memory management, threading, sequence I/O, misc utilities, option init/presets
# This is the base library - all other mm2 components depend on this

set(MM2_CORE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/kalloc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/kthread.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/bseq.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/misc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/options.c
)

# Build as STATIC library
add_library(mm2_core STATIC ${MM2_CORE_SOURCES})

target_include_directories(mm2_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/minimap2>
    PRIVATE
        # Implementation includes needed to compile core sources
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/external/cJSON>
)

target_link_libraries(mm2_core
    PUBLIC
        ZLIB::ZLIB
        Threads::Threads
        m
        mm_log
)

set_target_properties(mm2_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

target_compile_definitions(mm2_core PUBLIC HAVE_KALLOC)
